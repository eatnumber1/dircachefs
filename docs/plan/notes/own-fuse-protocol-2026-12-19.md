# dcfs speaks the FUSE protocol itself

Written by: Opus 5.5 (2026-12-19), a worker for Product

Status: design note for row F440, no code changed. Sources: the libfuse
the repository pins (BCR module `libfuse` 3.18.2, `MODULE.bazel`), dcfs at
main `1e36fe9f5`, and `~/Sources/linux` at v6.12 (`git show v6.12:PATH`)
and v7.3-rc7 (the checkout's HEAD), with the tags v6.13 to v7.2 read only
for the protocol minor each one carries. Nothing was built or run: where a
fact needs an experiment, the steps say which test pins it.

The ask (russ, 2026-12-19, F440): "For F440, we should drop libfuse and
speak the FUSE protocol ourselves. We'll need to do that for the
io_uring + coroutines change later anyway." libfuse's `lib/` is LGPL-2.1 and
statically linked into `//dcfs:main` and `//dcfs:main_static`, a release
blocker (`tools/licenses_violations.txt`), and it pulls in libnuma (F439)
through `lib/fuse_uring.c`, which dcfs never runs.

## 0. The answer in brief

- **What libfuse does for dcfs is small and mostly a memcpy.** dcfs uses
  the low-level API only, runs its own loop (`dcfs/session_loop.h`), already
  registers passthrough backing files with its own ioctl
  (`dcfs/ioctl_fuse_backing_open.h`), already turns splice and FUSE over
  io_uring off, and sends one notification (`INVAL_INODE`). What libfuse
  adds beyond copying structs is a short list (section 1.12): the
  timeout conversion, the open-flag mapping, the dirent padding, the INIT
  negotiation and its defaults, the opcode sanity checks, the interrupt
  bookkeeping, the `COPY_FILE_RANGE` clamp, the read-error handling, the
  mount's option parsing and its `/etc/mtab` update, and the signal
  handlers.
- **The trap is the INIT reply.** libfuse turns on, by default, flags
  dcfs never asks for (`ASYNC_READ`, `AUTO_INVAL_DATA`, `ASYNC_DIO`,
  `READDIRPLUS_AUTO`, `BIG_WRITES`, `MAX_PAGES` with 256 pages) and picks
  `max_write`, `max_readahead` and `time_gran`. The request budgets
  (`test/qemu/guest/request_budgets.txt`) and the exact I/O counts
  (`test/qemu/guest/cancel.expected`) rest on them. The new INIT reply must
  be byte-identical to libfuse's for every offer the tested kernels make;
  a differential test proves it before libfuse stops answering INIT
  (section 4).
- **The layer:** a pure wire module, `//dcfs:fuse_wire`, the one place that
  reads and writes FUSE structs; a device transport, `//dcfs:fuse_device`,
  that reads and writes `/dev/fuse` through `//dcfs:syscalls`; a typed
  dispatcher, `//dcfs:fuse_dispatch`, replacing `dcfs/fuse_ops.cc`; and the
  mount, `//dcfs:fuse_mount`. `FuseRequest` keeps its job (exactly one
  reply) but holds a reply sink instead of a `fuse_req_t`. A message is a
  request header, an opcode header and a payload, three spans: that split
  is what both `/dev/fuse` and FUSE over io_uring deliver, so one decoder
  and one encoder serve both transports (section 2).
- **Kernel range:** Linux 6.12 is protocol 7.41; every libfuse compat
  branch on the request and reply paths (all test minors below 24) is
  dead and goes. 7.42 (6.14) brings FUSE over io_uring, 7.45 (6.18)
  `COPY_FILE_RANGE_64`, which libfuse already answers today and dcfs must
  too (section 3).
- **Seven slices**, each green: the wire module beside libfuse; dcfs's own
  types at the `DirCacheFS` boundary; replies through the encoder; decoding
  and dispatch; the read loop, INIT and signals; the mount, which ends the
  link and takes the licence rows with it; deleting libfuse and numactl
  from the build (section 5).
- **Two questions for russ**, both about settings libfuse brought in
  (section 6): whether `FUSE_KERN_DEVICE` stays, and what `dcfs.fuse_opt`
  accepts once libfuse no longer parses it.

## 1. What dcfs takes from libfuse today

History (2026-12-21): this section describes dcfs as of 2026-12-19. Since
slices d and e of F440, dcfs reads `/dev/fuse` and answers INIT and
DESTROY itself (`dcfs/session_loop.cc:SessionLoop`), dispatches requests in
`dcfs/fuse_dispatch.cc`, and `dcfs/fuse_ops.cc` is deleted: sections 1.2,
1.3, 1.4 and 1.11 and every mention below of `fuse_ops.cc` or of libfuse
handling INIT, DESTROY, signals or the device reads are what slices d and
e replaced. libfuse still mounts (`fuse_session_new` and `fuse_session_mount`).

Every libfuse symbol dcfs's production code names, grouped, with the wire
structs of `include/uapi/linux/fuse.h` behind it and what libfuse does
beyond copying fields. The code is `dcfs/main.cc:RunDaemon`,
`dcfs/session_loop.cc`, `dcfs/fuse_ops.cc`, `dcfs/fuse_request.cc`,
`dcfs/dir_cache_fs.cc:DirCacheFS::Init` and
`dcfs/dir_cache_fs.cc:DirCacheFS::RegisterBackingFile`. libfuse citations
are to 3.18.2.

### 1.1 Mounting

- **Called:** `fuse_session_new` (with `struct fuse_args`,
  `FUSE_ARGS_INIT`, `fuse_opt_free_args`), `fuse_session_mount`,
  `fuse_session_fd`, `fuse_session_destroy`. Never
  `fuse_session_unmount` (dcfs never unmounts itself:
  `docs/rules/design/dcfs-never-unmounts.md`).
- **Options:** `RunDaemon` passes `-o` with `default_permissions`,
  `allow_other`, every `dcfs.fuse_opt` element, `fsname=SPEC` (libfuse's
  backslash escape of commas), `subtype=dcfs`, and `ro` for a read-only
  mount. `lib/fuse_lowlevel.c:fuse_session_new_versioned` parses its own
  options (`debug`, `allow_root`, `io_uring`, `io_uring_q_depth`) and
  refuses any option neither it nor `lib/mount.c:parse_mount_opts` knows,
  which is why `test/qemu/guest/lifecycle.sh`'s `fuse-opt-bad-rejected`
  expects exit 32. `lib/mount.c:fuse_mount_opts` sorts the rest into kernel
  options (`allow_other`, `default_permissions`, `blksize=`, `max_read=`,
  the SELinux contexts), kernel flags (`ro`, `rw`, `suid`, `nosuid`, `dev`,
  `nodev`, `exec`, `noexec`, `async`, `sync`, `dirsync`, `noatime`,
  `nodiratime`, `nostrictatime`, `symfollow`, `nosymfollow`) and options
  of its own (`fsname=`, `subtype=`, `blkdev`, `auto_unmount`, `user=`,
  `-n`, `-r`). The flags start at `MS_NOSUID|MS_NODEV`
  (`lib/mount.c:parse_mount_opts`).
- **The mount:** `lib/mount.c:fuse_mount_sys` opens `/dev/fuse` (or
  `$FUSE_KERN_DEVICE`) `O_RDWR|O_CLOEXEC`, then calls `mount(2)` with
  source `fsname`, type `fuse.dcfs`, the flags, and the data
  `fd=N,rootmode=40000,user_id=0,group_id=0` followed by the kernel
  options.
  `test/qemu/guest/fds_never_paths_test.cc:kMountLine` pins that call as
  strace prints it. On `ENODEV` with a subtype it retries as plain `fuse`
  (for a kernel without subtype support, which no supported kernel is).
  On `EPERM` it falls back to `fusermount3`
  (`lib/mount.c:fuse_kern_mount`), which a root daemon never needs
  (`docs/rules/design/root-required.md`).
- **Beyond the mount:** `lib/mount_util.c:fuse_mnt_add_mount` execs
  `/bin/mount -f` to record the mount in `/run/mount/utab` when
  `/etc/mtab` exists on a writable filesystem and `/run/mount/utab`
  exists (`lib/mount_util.c:mtab_needs_update`);
  `test/qemu/guest/fds_never_paths_test.cc`'s `WithoutLibfuseMtab`
  exempts exactly those calls.
  `lib/fuse_lowlevel.c:fuse_session_mount` first opens `/dev/null` until
  descriptors 0 to 2 are taken, and accepts a mount point `/dev/fd/N` (a
  descriptor opened by a parent), which dcfs never passes.
- **Wire:** none. The kernel half is `fs/fuse/inode.c:fuse_parse_param`
  (Linux v7.3-rc7): an unknown option fails `mount(2)` with `EINVAL`.

### 1.2 The session and its loop

- **Called:** `fuse_session_receive_buf`, `fuse_session_process_buf`,
  `fuse_session_exited`, `struct fuse_buf`, `fuse_req_userdata`,
  `fuse_req_ctx` (`struct fuse_ctx`: uid, gid, pid, umask),
  `fuse_req_interrupted`. `SessionLoop` owns the loop; libfuse owns the
  buffers, the request objects and the dispatch table
  (`lib/fuse_lowlevel.c:fuse_ll_ops`).
- **Ops dcfs fills** (`dcfs/fuse_ops.cc:MakeFuseOps`): `init`, `destroy`,
  `lookup`, `forget`, `forget_multi`, `getattr`, `setattr`, `readlink`,
  `mknod`, `mkdir`, `unlink`, `rmdir`, `symlink`, `rename`, `link`,
  `open`, `read`, `write`, `flush`, `release`, `fsync`, `opendir`,
  `readdir`, `readdirplus`, `releasedir`, `fsyncdir`, `statfs`, `setxattr`,
  `getxattr`, `listxattr`, `removexattr`, `access`, `create`, `fallocate`,
  `copy_file_range`, `lseek`, `ioctl`, `tmpfile`. Every other opcode
  libfuse answers `ENOSYS` itself: `GETLK`, `SETLK`, `SETLKW` (never sent:
  dcfs grants no lock flags, so the kernel locks locally), `BMAP` (fuseblk
  only), `POLL` (the kernel then sets `no_poll`), `STATX` (the kernel then
  sets `no_statx`; plan step 25.40 adds it), `SYNCFS` (sent only when
  `fc->sync_fs`, which only fuseblk and virtiofs set), `SETUPMAPPING` and
  `REMOVEMAPPING` (DAX only), `NOTIFY_REPLY` (sent only after a
  `RETRIEVE`, which dcfs never sends).
- **Sanity checks** (`lib/fuse_lowlevel.c:fuse_req_opcode_sanity_ok`):
  before INIT every opcode but `INIT` gets `EIO`; a second `INIT` gets
  `EIO`. `fuse_req_check_allow_root` refuses other users only under
  `allow_root`, which dcfs never sets.
- **No length checks.** `fuse_session_process_buf_internal` casts the
  buffer to the opcode's struct and reads names with `strlen`: it trusts
  the kernel's lengths entirely.

### 1.3 INIT

- **Called:** `init` (`dcfs/fuse_ops.cc`'s `Init`, then
  `DirCacheFS::Init`) with `struct fuse_conn_info` (`capable_ext`,
  `want_ext`, `proto_major`, `proto_minor`, `max_read`,
  `max_backing_stack_depth`), `fuse_set_feature_flag`,
  `fuse_unset_feature_flag`, the `FUSE_CAP_*` constants.
- **Wire:** `struct fuse_init_in` (major, minor, `max_readahead`, `flags`,
  `flags2`, unused) and `struct fuse_init_out` (major, minor,
  `max_readahead`, `flags`, `max_background`, `congestion_threshold`,
  `max_write`, `time_gran`, `max_pages`, `map_alignment`, `flags2`,
  `max_stack_depth`, `request_timeout`, unused).
- **What libfuse does** (`lib/fuse_lowlevel.c:_do_init`):
  - Refuses major below 7 with `EPROTO`; for major above 7 replies its
    own version and waits for a second INIT (the kernel's major is 7).
  - Joins `flags2` as the upper 32 bits when `FUSE_INIT_EXT` is offered,
    and maps each kernel flag to a `FUSE_CAP_*` bit. Two capabilities are
    not kernel flags: `FUSE_CAP_IOCTL_DIR` for any minor from 18 (the
    kernel forwards directory ioctls to every daemon of minor 18 or later,
    `fs/fuse/dir.c:fuse_dir_ioctl`, Linux v7.3-rc7; libfuse answers them
    `ENOTTY` unless wanted) and the splice capabilities for any minor from
    14.
  - Turns on by default, when offered: `ASYNC_READ`, `AUTO_INVAL_DATA`,
    `ASYNC_DIO`, `IOCTL_DIR`, `ATOMIC_O_TRUNC`, `READDIRPLUS` and
    `READDIRPLUS_AUTO` (dcfs fills both `readdir` and `readdirplus`),
    `OVER_IO_URING`; then calls `init`. dcfs's `DirCacheFS::Init` adds
    `EXPORT_SUPPORT`, `READDIRPLUS`, `CACHE_SYMLINKS`, `PASSTHROUGH`,
    `IOCTL_DIR`, and requires `POSIX_ACL`, `DONT_MASK` and
    `HANDLE_KILLPRIV_V2` (refusing the INIT without them); it unsets
    `ATOMIC_O_TRUNC`, `OVER_IO_URING` and `SPLICE_READ`, and sets
    `max_read` (from `-o max_read=`) and `max_backing_stack_depth`.
  - Refuses with `EPROTO` (and ends the session) a want not in capable
    (`want_flags_valid`); `dcfs/fuse_ops.cc`'s `Init` refuses an INIT
    through exactly that, by wanting the highest unoffered bit
    (`std::bit_floor(~capable_ext)`), since `init` cannot fail. Refuses too
    a `conn.max_read` different from the mount option's, a check of
    libfuse's own bookkeeping (the kernel takes `max_read` from the mount
    options alone and `fuse_init_out` has no such field).
  - Sizes: `max_write` starts at 256 pages
    (`FUSE_DEFAULT_MAX_PAGES_LIMIT` times the page size, 1 MiB on 4 KiB
    pages) and the read buffer at `max_write` plus 4 KiB
    (`FUSE_BUFFER_HEADER_SIZE`); a kernel without `FUSE_MAX_PAGES` caps it
    at 32 pages. dcfs reads through `fuse_session_receive_buf`, the
    external path, whose buffer never grows, so `max_write` stays 1 MiB.
    The reply carries `FUSE_MAX_PAGES` with `max_pages` from `max_write`
    (256) when offered, `max_readahead` as the kernel offered it (libfuse's
    own starts at `UINT_MAX`), `max_background` and
    `congestion_threshold` 0 (the kernel keeps its defaults:
    `fs/fuse/inode.c:process_init_limits`, Linux v7.3-rc7), `time_gran` 1,
    `max_stack_depth` as `max_backing_stack_depth` plus one when
    passthrough is wanted, always `FUSE_BIG_WRITES`, `FUSE_INIT_EXT` and
    `flags2` when offered, the minor libfuse was built for (45), and no
    `request_timeout`.
  - So the INIT reply dcfs sends today grants exactly, of what is offered:
    `ASYNC_READ`, `EXPORT_SUPPORT`, `BIG_WRITES`, `DONT_MASK`,
    `AUTO_INVAL_DATA`, `DO_READDIRPLUS`, `READDIRPLUS_AUTO`, `ASYNC_DIO`,
    `POSIX_ACL`, `MAX_PAGES`, `CACHE_SYMLINKS`, `HANDLE_KILLPRIV_V2`,
    `PASSTHROUGH`, `INIT_EXT`. Not granted: locks, `ATOMIC_O_TRUNC`,
    `WRITEBACK_CACHE`, `PARALLEL_DIROPS`, `SETXATTR_EXT`,
    `EXPLICIT_INVAL_DATA`, `NO_OPEN_SUPPORT`, `OVER_IO_URING`,
    `REQUEST_TIMEOUT`, the security context and supplementary group
    extensions. The new layer must request each of the first list
    explicitly, with the reason in `DirCacheFS::Init`, because nothing
    defaults any more.

### 1.4 Reading requests

- **Called:** `fuse_session_receive_buf`, after `SessionLoop` made the
  descriptor non-blocking and polled it
  (`dcfs/session_loop.cc:SetNonBlocking`).
- **What libfuse does**
  (`lib/fuse_lowlevel.c:_fuse_session_receive_buf`): splice is off
  (`DirCacheFS::Init`), so a plain `read` into a `malloc`'d buffer of
  `se->bufsize`. `ENODEV` exits the session and returns 0 (the mount was
  unmounted); `ENOENT` restarts the read; `EINTR` and `EAGAIN` return
  unlogged; anything else is logged and returned. A read shorter than
  `struct fuse_in_header` is `EIO`. `SessionLoop` turns 0 into "the
  device is gone, OK", `EINTR` and `EAGAIN` into "poll again", and the
  rest into an error status.
- **The kernel's side** (`fs/fuse/dev.c:fuse_dev_do_read`, Linux v6.12 and
  v7.3-rc7): `EINVAL` for a buffer smaller than
  `max(FUSE_MIN_READ_BUFFER, in_header + write_in + max_write)`;
  `EAGAIN` on a non-blocking descriptor with nothing queued; `ENODEV`
  once the connection is gone, `ECONNABORTED` instead when it was aborted
  (fusectl's `abort`); a request too big for the buffer is failed to its
  caller with `EIO` and the read goes on. It hands out interrupts first,
  then forgets and requests, interleaved. No path returns
  `ENOENT` at either version, so libfuse's restart on it is unreachable.

### 1.5 Decoding, opcode by opcode

The opcode header is the request's first argument, which the kernel puts
right after `struct fuse_in_header` on `/dev/fuse` and in the separate
`op_in` area over io_uring (section 2.4). Names end with a NUL; libfuse
finds the second name of a pair by `strlen`.

| Opcode | Opcode header | Payload | What libfuse adds |
| --- | --- | --- | --- |
| `LOOKUP` | none | name | |
| `FORGET` | `fuse_forget_in` | none | no reply |
| `GETATTR` | `fuse_getattr_in` | none | `fh` only under `FUSE_GETATTR_FH` |
| `SETATTR` | `fuse_setattr_in` | none | see below |
| `READLINK` | none | none | |
| `SYMLINK` | none | name, target | |
| `MKNOD` | `fuse_mknod_in` | name | umask into the context |
| `MKDIR` | `fuse_mkdir_in` | name | umask into the context |
| `UNLINK`, `RMDIR` | none | name | |
| `RENAME` | `fuse_rename_in` | old, new | flags 0 |
| `RENAME2` | `fuse_rename2_in` | old, new | |
| `LINK` | `fuse_link_in` | new name | node id is the new parent |
| `OPEN`, `OPENDIR` | `fuse_open_in` | none | drops `open_flags` |
| `READ` | `fuse_read_in` | none | |
| `WRITE` | `fuse_write_in` | data | keeps only `FUSE_WRITE_CACHE` |
| `STATFS` | none | none | |
| `RELEASE`, `RELEASEDIR` | `fuse_release_in` | none | |
| `FSYNC`, `FSYNCDIR` | `fuse_fsync_in` | none | `datasync` is bit 0 |
| `SETXATTR` | `fuse_setxattr_in` | name, value | 8-byte header unless EXT |
| `GETXATTR` | `fuse_getxattr_in` | name | |
| `LISTXATTR` | `fuse_getxattr_in` | none | |
| `REMOVEXATTR` | none | name | |
| `FLUSH` | `fuse_flush_in` | none | |
| `ACCESS` | `fuse_access_in` | none | |
| `CREATE` | `fuse_create_in` | name | umask; drops `open_flags` |
| `TMPFILE` | `fuse_create_in` | none | umask |
| `INTERRUPT` | `fuse_interrupt_in` | none | section 1.8 |
| `IOCTL` | `fuse_ioctl_in` | input bytes | `ENOTTY` for a dir unless wanted |
| `BATCH_FORGET` | `fuse_batch_forget_in` | `fuse_forget_one` array | no reply |
| `FALLOCATE` | `fuse_fallocate_in` | none | |
| `READDIR`, `READDIRPLUS` | `fuse_read_in` | none | |
| `LSEEK` | `fuse_lseek_in` | none | |
| `COPY_FILE_RANGE` | `fuse_copy_file_range_in` | none | `len` clamped |
| `COPY_FILE_RANGE_64` | `fuse_copy_file_range_in` | none | 64-bit reply |
| `DESTROY` | none | none | calls `destroy`, replies OK |

The details:

- **SETATTR** (`lib/fuse_lowlevel.c:_do_setattr`): converts the struct to a
  `struct stat`, moves `fh` out under `FATTR_FH`, and masks `valid` to the
  `FATTR_*` bits it passes on (`MODE`, `UID`, `GID`, `SIZE`, `ATIME`,
  `MTIME`, `ATIME_NOW`, `MTIME_NOW`, `CTIME`, `KILL_SUIDGID` as its
  `FUSE_SET_ATTR_KILL_SUID`, and also bit 12, its `FUSE_SET_ATTR_KILL_SGID`,
  which the kernel never sends), dropping `FATTR_LOCKOWNER`; a request
  whose word holds a bit dcfs makes no change for (that one) still "sets
  something", so it runs no chown(-1, -1)
  (`AttrChanges::unnamed_bits`, `dcfs/fuse_ops.cc:ToAttrChanges`). dcfs ORs in
  `FUSE_SET_ATTR_KILL_PRIV` (bit 14), a libfuse constant that is no kernel
  bit, as an in-process marker (`dcfs/dir_cache_fs.cc:DirCacheFS::Setattr`).
- **WRITE** (`_do_write`): `fi.flags` is `fuse_write_in.flags` (the
  file's open flags, which dcfs's declined path reads: `FileIoOf`),
  `fi.writepage` is `FUSE_WRITE_CACHE`; `FUSE_WRITE_KILL_SUIDGID` is
  dropped (`docs/design.md:caller-credentials` says why dcfs does not need
  it today).
- **COPY_FILE_RANGE** (`_do_copy_file_range`): clamps `len` to
  `0xfffff000`, because its reply, `fuse_write_out.size`, is 32 bits.
  `_do_copy_file_range_64` passes `len` whole and marks the request so
  that `fuse_reply_write` sends `fuse_copy_file_range_out` instead. The
  kernel from 7.45 sends `COPY_FILE_RANGE_64` first and falls back to the
  32-bit opcode only after an `ENOSYS`
  (`fs/fuse/file.c:__fuse_copy_file_range`, Linux v7.3-rc7), so the
  6.18 and latest guests reach dcfs's handler through `_64` today.
- **SETXATTR** (`do_setxattr`): the opcode header is
  `FUSE_COMPAT_SETXATTR_IN_SIZE` (8 bytes) unless `SETXATTR_EXT` was
  granted, which dcfs never grants (libfuse would not pass
  `setxattr_flags` on: `DirCacheFS`'s `SetCapFsetidForAcl` comment).
- **Contexts:** uid, gid and pid come from the request header; the umask
  only from `MKNOD`, `MKDIR`, `CREATE` and `TMPFILE` (zero otherwise,
  `dcfs/credentials.h:Credentials`).

### 1.6 Encoding replies

- **Called** (`dcfs/fuse_request.cc`): `fuse_reply_entry`,
  `fuse_reply_attr`, `fuse_reply_readlink`, `fuse_reply_open`,
  `fuse_reply_create`, `fuse_reply_write`, `fuse_reply_lseek`,
  `fuse_reply_ioctl`, `fuse_reply_buf`, `fuse_reply_xattr`,
  `fuse_reply_statfs`, `fuse_reply_err`, `fuse_reply_none`,
  `fuse_add_direntry`, `fuse_add_direntry_plus` (also as a size measure
  with a null buffer: `dcfs/dir_cache_fs.cc`'s `DirEntrySize`), with
  `struct fuse_entry_param`, `struct fuse_file_info` (`fh`, `flags`,
  `backing_id`, `keep_cache`, `direct_io`) and `fuse_ino_t`.
- **Framing** (`lib/fuse_lowlevel.c:fuse_send_reply_iov_nofree`): a
  `struct fuse_out_header` (`len`, `error`, `unique`) then the body, by
  one `writev`. An error outside `[-999, 0]`, or one `strerrordesc_np`
  does not know, becomes `-ERANGE`. The kernel refuses (`EINVAL`) an
  error reply that carries a body, a reply longer than the request's
  reply arguments, or a shorter one unless the last argument is variable
  (`fs/fuse/dev.c:fuse_dev_do_write` and `fuse_copy_out_args`, Linux
  v7.3-rc7), and answers `ENOENT` for a unique it no longer waits for
  (`dcfs/fuse_request.cc`'s `ReplyOutcomeToStatus`).
- **Bodies:**
  - `entry`: `fuse_entry_out` (`nodeid`, `generation`, `entry_valid`,
    `attr_valid` and their nanoseconds, `fuse_attr`); a negative entry is
    node id 0 with `entry_valid`.
  - `attr`: `fuse_attr_out` (`attr_valid`, its nanoseconds, a dummy,
    `fuse_attr`).
  - `fuse_attr` from `struct stat` (`convert_stat`): `ino`, `mode`,
    `nlink`, `uid`, `gid`, `rdev`, `size`, `blksize`, `blocks`, the three
    times and nanoseconds; `flags` 0 (no `FUSE_ATTR_SUBMOUNT`). `rdev` is
    the low 32 bits of glibc's `dev_t`, which equals the kernel's
    `new_encode_dev` for every major below 4096 and minor below 2^20,
    the whole kernel range; times are cast to `uint64_t` and back.
  - Timeouts (`calc_timeout_sec`, `calc_timeout_nsec`) from a `double`:
    negative is 0; above `ULONG_MAX` is `ULONG_MAX`; nanoseconds at or above
    0.999999999 become 999999999. dcfs passes
    `absl::ToDoubleSeconds(duration)`, so an infinite duration is
    `UINT64_MAX` seconds and 999999999 ns, which
    `test/qemu/guest/kernel_facts_test.cc`'s `kLongestSeconds` and
    `kLongestNanoseconds` rely on.
  - `open`: `fuse_open_out` (`fh`, `open_flags`, `backing_id`) from
    `fuse_file_info` (`fill_open`): `FOPEN_PASSTHROUGH` and `backing_id`
    when the id is positive; `FOPEN_DIRECT_IO`, `FOPEN_KEEP_CACHE`,
    `FOPEN_CACHE_DIR`, `FOPEN_NONSEEKABLE`, `FOPEN_NOFLUSH`,
    `FOPEN_PARALLEL_DIRECT_WRITES` from their bits.
  - `create` (also `TMPFILE`'s): `fuse_entry_out` then `fuse_open_out`.
  - `write`: `fuse_write_out.size`; for `COPY_FILE_RANGE_64`,
    `fuse_copy_file_range_out.bytes_copied`.
  - `lseek`: `fuse_lseek_out`. `xattr` (size only, for a size-0 query):
    `fuse_getxattr_out`. `statfs`: `fuse_statfs_out` (`fuse_kstatfs` from
    `struct statvfs`: `bsize`, `frsize`, `blocks`, `bfree`, `bavail`,
    `files`, `ffree`, `namelen`).
  - `ioctl`: `fuse_ioctl_out` (`result`, then zero `flags`, `in_iovs`,
    `out_iovs`) then the output bytes; a negative `result` with a zero
    header error is how the caller's errno travels.
  - `readlink`, `read`, xattr values and lists: the bytes alone
    (`readlink` without its NUL).
  - Directory entries (`fuse_add_direntry`): `fuse_dirent` (`ino` is
    `st_ino`, `off`, `namelen`, `type` is `(st_mode & S_IFMT) >> 12`) and
    the name, zero-padded to 8 bytes (`FUSE_DIRENT_ALIGN`);
    `fuse_add_direntry_plus` puts a zeroed then filled `fuse_entry_out`
    first. Each returns the padded size without writing when it does not
    fit, which `AppendDirEntries` uses to stop.
  - `none` (forget, batch forget): nothing is written.
- **Compat sizes** for minors below 9 (`entry`, `attr`), below 4
  (`statfs`), below 5 and below 23 (`init`): dead from 7.41.

### 1.7 Notifications

- **Called:** `fuse_lowlevel_notify_inval_inode` with a negative offset
  (attributes only: `dcfs/session_loop.cc:SessionLoop::DropAttributes`).
  dcfs calls no other notification (`DirCacheFS`'s comment above
  `Unlink` says why it never sends `INVAL_ENTRY`).
- **Wire:** a `fuse_out_header` with `unique` 0 and `error` the notify
  code (`FUSE_NOTIFY_INVAL_INODE`), then
  `fuse_notify_inval_inode_out` (`ino`, `off`, `len`), written to the
  device like a reply. The write's error is the notification's result:
  `ENOENT` for an inode the kernel does not hold
  (`fs/fuse/inode.c:fuse_reverse_inval_inode`, Linux v7.3-rc7). libfuse
  adds only `ENOSYS` below minor 12.
- **Available, unused:** `INVAL_ENTRY` (and its `FUSE_EXPIRE_ONLY`
  flag), `DELETE`, `STORE`, `RETRIEVE`, `POLL`, `RESEND` (7.40),
  `INC_EPOCH` (7.44), `PRUNE` (7.45). None goes over io_uring: the kernel
  refuses a unique of 0 there
  (`fs/fuse/dev_uring.c:fuse_uring_out_header_has_err`, Linux v7.3-rc7).

### 1.8 Interrupts

- **Called:** `fuse_req_interrupted`, from `SessionLoop::Interrupted`
  after `SessionLoop::Drain` handed every `INTERRUPT` it read to
  `fuse_session_process_buf`.
- **Wire:** a header whose `unique` is the target's with
  `FUSE_INT_REQ_BIT` set, then `fuse_interrupt_in.unique`
  (`fs/fuse/dev.c:fuse_read_interrupt`, Linux v7.3-rc7). No reply is
  due; a reply with that bit and `EAGAIN` makes the kernel queue the
  interrupt again, and `ENOSYS` turns interrupts off for the connection
  (`fs/fuse/dev.c:fuse_dev_do_write`, Linux v7.3-rc7).
- **What libfuse does** (`find_interrupted`, `check_interrupt`): marks
  the target if it is among the requests it is processing; otherwise keeps
  the interrupt on a list, and each time it starts a request either marks
  that request (if the list names it) or answers the list's oldest entry
  `EAGAIN`. dcfs's drain can read a request ahead
  (`SessionLoop::Drain` queues it), and an interrupt of that queued
  request then waits on libfuse's list until the request is processed;
  with two requests read ahead, the first one's processing answers the
  second one's interrupt `EAGAIN` and the kernel sends it again.
- **The kernel's side:** it queues an interrupt only for a request a
  daemon has read (`FR_SENT`: `fs/fuse/dev.c:request_wait_answer`) and
  removes it when the request ends (`fs/fuse/dev.c:fuse_request_end`,
  Linux v6.12 and v7.3-rc7). So with one thread that reads, dispatches and
  replies, every interrupt dcfs reads names a request dcfs has read and
  not answered: the one being served, or one it read ahead.

### 1.9 Forget and batch forget

- **Called:** the `forget` and `forget_multi` ops (`fuse_forget_data`
  is `fuse_forget_one`: `nodeid`, `nlookup`), and `fuse_reply_none`.
- **Wire:** `fuse_forget_in.nlookup`; `fuse_batch_forget_in.count` then
  `count` of `fuse_forget_one`. libfuse does not check `count` against
  the message's length. No reply is ever written.

### 1.10 Passthrough

- `FUSE_DEV_IOC_BACKING_OPEN` is dcfs's own already
  (`dcfs/ioctl_fuse_backing_open.h`, through `syscalls::ioctl`, on
  `fuse_session_fd`). `FUSE_DEV_IOC_BACKING_CLOSE` goes through
  `fuse_passthrough_close` (`FuseRequest::PassthroughClose`), a bare
  ioctl that logs at ERR on failure. The wire's part is
  `fuse_open_out.backing_id` and `FOPEN_PASSTHROUGH` (section 1.6) and
  `fuse_init_out.max_stack_depth` (section 1.3).

### 1.11 Signals and the end

- **Called:** `fuse_set_signal_handlers`, `fuse_remove_signal_handlers`.
  They make `SIGHUP`, `SIGINT` and `SIGTERM` set the session's exit flag
  and ignore `SIGPIPE` (`lib/fuse_signals.c`). `SessionLoop` sees the flag
  after its poll returns `EINTR`. A signal that lands after
  `SessionLoop::Run` checked `fuse_session_exited` and before `poll`
  sleeps is not seen until the next message or extra wakes the poll: a
  window libfuse's design leaves open.
- **The end** (`dcfs/main.cc`'s `AbortConnection`): `/dev/null` is
  `dup2`'d over the session's descriptor, which releases `/dev/fuse` and
  aborts the connection, then `fuse_session_destroy` calls `destroy`
  (`DirCacheFS::Destroy`) when INIT was answered and no `DESTROY` came,
  and closes the `/dev/null`. `DESTROY` itself is sent only to fuseblk
  and virtiofs mounts (`fc->destroy`), never to dcfs's, but the forged
  request harness sends it (`dcfs/dir_cache_fs_test.cc`).

### 1.12 Everything libfuse does beyond a memcpy

1. The timeout conversion (section 1.6), whose infinite case must stay
   `UINT64_MAX` seconds and 999999999 ns.
2. The open-flag mapping and the dirent layout and padding.
3. The INIT defaults and sizes (section 1.3), and the refusal path dcfs
   bends to its use.
4. The opcode sanity checks and the `ENOSYS` answers.
5. The interrupt list and its `EAGAIN` answers.
6. The `COPY_FILE_RANGE` clamp and the 64-bit reply.
7. The error-range check of a reply (`ERANGE`).
8. The read errors (`ENODEV` ends, `ENOENT` restarts, `EINTR`, `EAGAIN`).
9. The mount: option sorting, `MS_NOSUID|MS_NODEV`, the `fd=` data, the
   subtype retry, the fusermount fallback, the mtab update, descriptors 0
   to 2.
10. The signal handlers.
11. Everything else is a field copy, with every compat branch dead at
    7.41.

**Slice d's disposition of each handler** (read from libfuse 3.18.2's
`lib/fuse_lowlevel.c`, every `do_*` and `_do_*`, 2026-12-21; slice d
moves everything but INIT and DESTROY to dcfs):

| What libfuse does | Disposition in slice d |
| --- | --- |
| GETATTR's handle only under `FUSE_GETATTR_FH` | reproduced: fuse_wire's decoder |
| RENAME's flags 0; LINK's node id as the new parent | reproduced: decoder |
| FSYNC and FSYNCDIR `datasync` from bit 0 | reproduced: decoder |
| WRITE's `writepage` from `FUSE_WRITE_CACHE` | reproduced: decoder |
| SETXATTR's 8-byte header without `SETXATTR_EXT` | reproduced: decoder |
| `COPY_FILE_RANGE`'s clamp to `0xfffff000`; `_64` whole, wide reply | reproduced: decoder (clamp), `FuseRequest` (width from the opcode) |
| the umask from MKNOD, MKDIR, CREATE and TMPFILE into the context | reproduced: `FuseRequest` takes it from the decoded body, uid, gid and pid from the header, one source each |
| SETATTR's `valid` mask (ten bits, bit 12, `FATTR_FH` moved, `FATTR_LOCKOWNER` dropped) | reproduced, and every bit above 11 counted as unnamed (section 5e) |
| BATCH_FORGET's array to `forget_multi`, no reply | reproduced: dispatcher |
| `ENOSYS` for every op dcfs does not fill | reproduced: dispatcher (`UnsupportedRequest`) |
| `EIO` for every opcode before INIT and for INIT after INIT | reproduced: decoder's `SessionState`, which `SessionLoop` keeps; INIT itself stays libfuse's |
| DESTROY: `destroy`, `got_destroy`, `got_init` 0, reply OK | stays libfuse's in slice d (section 5d) |
| the interrupt list and its `EAGAIN` answers | dropped: section 2.6, invariant 5; section 5d |
| a reply error outside `[-999, 0]` becomes `ERANGE` | reproduced: `ReplyError` |
| a device write's `ENOENT` is "interrupted", not an error | reproduced: `ReplyOutcomeToStatus` |
| OPEN's and CREATE's `open_flags`, WRITE's `KILL_SUIDGID`, READ's and WRITE's `lock_owner` | dropped, as libfuse drops them: no op reads them |
| FLUSH's `fi.flush = 1` | dropped: `DirCacheFS::Flush` never read it |
| IOCTL on a directory answered `ENOTTY` unless `IOCTL_DIR` is wanted | dropped: `DirCacheFS::Init` always wants it, so unreachable |
| `fuse_passthrough_close`'s ERR log | dropped: the callers handle the status |
| `perror` on a failed device write | dropped: dcfs logs through `ReplyFailureAndLogIfNotOk` |
| `allow_root`, debug logs, `ENOMEM` on a request's allocation, splice and `write_buf`, `ioctl_64bit` (32-bit only), `no_interrupt`, every compat branch below minor 24 | not applicable |
| NOTIFY_REPLY | not applicable: sent only after a `RETRIEVE`, which dcfs never sends |
| CUSE_INIT (libfuse: `EIO`) | answered `ENOSYS`: a fuse mount's kernel never sends it (only `cuse_channel_open` does) |

## 2. The protocol layer

### 2.1 Modules

- **`third_party/linux_uapi`: the uapi header.** A copy of
  `include/uapi/linux/fuse.h` from the newest pinned kernel
  (`@linux_latest_tarball`, 7.3.9, minor 46), dual-licensed
  `(GPL-2.0 WITH Linux-syscall-note) OR BSD-2-Clause`, declared
  BSD-2-Clause in `tools/licenses.json` as libfuse's `fuse_kernel.h` is
  today. The sysroot's `linux-libc-dev` 6.12.107 has minor 41, which lacks
  `COPY_FILE_RANGE_64` and the io_uring structs; libfuse's
  `fuse_kernel.h` (minor 45) leaves with libfuse. Both define
  `_LINUX_FUSE_H`, so whichever a file includes first wins: every target
  that includes `<linux/fuse.h>` or `"fuse_kernel.h"` today (`git grep`
  finds 19 files) moves to the copy, and `//dcfs:fuse_wire`'s header
  pins it with `static_assert(FUSE_KERNEL_MINOR_VERSION >= 46)`. Vendoring, not
  extracting from the tarball, keeps the minor dcfs speaks a deliberate
  edit rather than a side effect of moving the latest kernel.
- **`//dcfs:fuse_wire`: the one place that knows the wire format.** Pure:
  no syscalls, no `//dcfs:syscalls` dependency, so its tests are host tests
  that link no kernel layer. It decodes a message into a typed request and
  encodes typed replies, notifications and the INIT reply. Structs are
  read and written by `std::memcpy` into locals, never by casting a
  buffer, so alignment and aliasing never matter. Its public types are
  dcfs's own; the uapi structs and `FUSE_*` constants stay in its source file
  and its tests, except the few the rest of dcfs names as values
  (`FUSE_ROOT_ID`, `FUSE_IOCTL_*` flags, `FUSE_BACKING_STACKED_OVER`), which
  it re-exports as typed constants.
- **`//dcfs:fuse_device`: the `/dev/fuse` transport.** Owns the device's
  `FileDescriptor`; reads a message (`syscalls::read`), writes a reply or
  a notification (`syscalls::writev`), registers and closes backing files
  (`FUSE_DEV_IOC_BACKING_OPEN`, and a new
  `IoctlRequest<FUSE_DEV_IOC_BACKING_CLOSE>` beside it). `DirCacheFS`
  reaches the two ioctls through a small interface the device implements,
  in place of `DirCacheFS::set_session` and `fuse_session_fd`. Interface
  in section 2.3.
- **`//dcfs:fuse_dispatch`: the typed dispatch table,** replacing
  `dcfs/fuse_ops.cc`: one `Serve` per request type, each calling the same
  `DirCacheFS` method as today inside the same `Serve` frame (protocol
  events, invariant checks, interrupts, the mount point stand-in, the sync
  point). It owns the opcode sanity rules of section 1.2 and answers
  `ENOSYS` to the opcodes of section 1.2's list.
- **`//dcfs:fuse_mount`: the mount.** Opens `/dev/fuse` through
  `//dcfs:syscalls`, builds the `mount(2)` arguments from
  `MountOptions` (source, type `fuse.dcfs`, flags, the `fd=` data and the
  kernel options), and mounts. A pure `MountCall BuildMountCall(...)` is
  what its unit test checks against
  `test/qemu/guest/fds_never_paths_test.cc:kMountLine`.
- **`FuseRequest` stays,** with its public `Reply*` methods unchanged in
  meaning: it now holds a `ReplySink&`, the request's ticket (section
  2.3) and the decoded caller (uid, gid, pid, umask) instead of a
  `fuse_req_t`. `PassthroughClose` moves off it to the device (it needs no
  request). `SessionLoop` stays the single-threaded loop, reading through
  `fuse_device` instead of libfuse.

### 2.2 Typed requests and replies

- **Requests:** one struct per opcode family (`LookupRequest` with the
  parent and the name, `SetattrRequest` with the inode, the changes and
  an optional handle, `WriteRequest` with the handle, offset, data, open
  flags and write flags, and so on), with names and data as
  `std::string_view` and `std::span<const char>` into the message's
  bytes, and a `std::variant` of them. A field the kernel sends only under
  a flag is a `std::optional` (`GetattrRequest::fh` under
  `FUSE_GETATTR_FH`, `SetattrRequest::fh` under `FATTR_FH`), never a
  zero that means "absent". The umask is a field of the four requests that
  carry it, not of the header. `SetattrRequest::changes` is a typed set of
  the kernel's `FATTR_*` bits; dcfs's own "remove privileges" marker
  (today libfuse's bit 14) becomes a separate `bool` inside
  `DirCacheFS::Setattr`, so no kernel bit and no dcfs bit share a word.
- **Decoding refuses, never guesses.** An opcode header shorter than its
  struct, a name without its NUL inside the payload, a `WRITE` whose
  `size` is not the payload's length, a `BATCH_FORGET` whose `count`
  overruns the payload, a nonzero `total_extlen` (dcfs grants no
  extension), or any opcode before INIT but INIT: the request is answered
  `EIO` and logged at ERROR, as the kernel's own malformed reply is
  `EINVAL`. None is reachable from a correct kernel; each is one check
  in one place. The ERROR is logged once per opcode per run (slice d),
  so a kernel that sends one malformed kind does not flood the log.
- **But a grown header is read by its prefix** (slice d, 2026-12-21).
  The kernel grows a struct only at its end and sends it grown, whatever
  minor the daemon named, where nothing follows it: `fuse_read_in` gained
  `lock_owner` and `flags` at 7.9 and has no `FUSE_COMPAT_*_IN_SIZE`
  (`include/uapi/linux/fuse.h`, Linux v7.3-rc7). Where a name or data
  follows, it sends the size the daemon's minor knows
  (`FUSE_COMPAT_MKNOD_IN_SIZE`, `FUSE_COMPAT_WRITE_IN_SIZE`,
  `FUSE_COMPAT_SETXATTR_IN_SIZE`: `fs/fuse/dev.c:fuse_adjust_compat`,
  `fs/fuse/file.c:fuse_write_args_fill`, `fs/fuse/xattr.c:fuse_setxattr`).
  So:
  - at least its size (the tail ignored, as libfuse ignores it): INIT;
    FORGET, INTERRUPT, GETATTR, SETATTR, ACCESS, OPEN, OPENDIR, READ,
    READDIR, READDIRPLUS, RELEASE, RELEASEDIR, FSYNC, FSYNCDIR, FLUSH,
    FALLOCATE, LSEEK, both copies and LISTXATTR, whose header ends the
    message; READLINK, STATFS and DESTROY, which have no arguments;
  - exactly its size: MKNOD, MKDIR, CREATE, TMPFILE, RENAME, RENAME2,
    LINK, GETXATTR, SETXATTR, WRITE, IOCTL and BATCH_FORGET, where a
    longer header could not be told from the payload; bytes after the
    last name or data are refused (a later argument comes as an
    extension, `total_extlen`).
  `dcfs/fuse_wire_test.cc`'s `ALongerHeaderWithNothingAfterItIsReadByItsPrefix`
  and `AGrownHeaderBeforeAPayloadIsRefused`, and the `*_longer` cases of
  `dcfs/fuse_wire_request_golden.txt`, pin it.
- **Replies:** small value types (`EntryReply`: node id, generation,
  attributes and the two timeouts; `OpenReply`: handle, backing id,
  `keep_cache`, `direct_io`; `CopiedReply`: the bytes copied; and so on)
  encoded into a body by one function each, and an `Errno` type for the
  error path whose construction keeps it in `[1, 511]` (the kernel's
  bound, `fs/fuse/dev.c:fuse_dev_do_write`, Linux v7.3-rc7).
  `FuseRequest::ReplyWrite` splits: `ReplyWritten` for `WRITE`,
  `ReplyCopied` for both copy opcodes, which picks the 32- or 64-bit body
  from the request it answers.
- **Timeouts** are `absl::Duration` converted exactly (seconds by
  `absl::IDivDuration`, the remainder in nanoseconds), saturating to
  `UINT64_MAX` and 999999999 for `absl::InfiniteDuration()` and clamping
  negative to zero, as libfuse does. libfuse's `double` path can lose a
  nanosecond on some finite values; dcfs's timeouts are zero or
  infinite (`dcfs/dir_cache_fs.cc:kKernelCacheTimeout`,
  `DirCacheFS::AttrTimeoutFor`), where both agree, and the differential
  test covers exactly those; a unit test covers the exact path for
  finite values.
- **Directory entries:** a `DirentWriter` over a buffer of the request's
  size, with `Fits(name)` and `Append(...)` and a `constexpr` size
  function that replaces `DirEntrySize` and `DirEntryPlusSize`.
- **INIT:** `InitOffer` (the kernel's major, minor, `max_readahead` and
  64-bit flags, decoded once) and `InitReply`, built by
  `DirCacheFS::Init`, which now returns `absl::StatusOr<InitReply>`: a
  failed status is a refusal, sent as `EPROTO` (what libfuse sends, so
  the kernel and `SessionLoop::Run`'s status are as today), with no bit
  trick. `InitReply` grants a flag only through `InitOffer::Grant(flag)`,
  which returns false for one not offered, keeping libfuse's
  `fuse_set_feature_flag` rule that a reply never names an unoffered
  flag. The negotiated values (`Negotiated`: minor, granted flags,
  `max_write`, `max_pages`, `time_gran`, passthrough, stack depth) are a
  value the decoder takes, since an opcode header's size depends on them
  (`SETXATTR` under `SETXATTR_EXT`).

### 2.3 The transport interface

What both transports provide is a source of messages and a sink for
replies; notifications and the backing ioctls always go to the device.

```cpp
// Where a request came from, so its reply can go back the same way:
// nothing for /dev/fuse, the queue and entry for FUSE over io_uring.
class Ticket;

// One message as the transport delivered it. The spans stay valid
// until the request's reply is sent (io_uring) or its handler returns
// (/dev/fuse; a message read ahead owns a copy).
struct RawMessage {
  RequestHeader header;             // fuse_in_header, decoded
  std::span<const char> op_header;  // the opcode header, maybe empty
  std::span<const char> payload;    // names, data, forget array
  Ticket ticket;
};

class ReplySink {
 public:
  virtual ~ReplySink() = default;
  // Sends the reply to `ticket`'s request: `error` 0 with `body`, or an
  // error with no body. Consumes the ticket whatever the outcome.
  virtual absl::Status Reply(Ticket ticket, uint64_t unique,
                             ReplyError error,
                             std::span<const struct iovec> body) = 0;
};
```

- **`/dev/fuse`** (`FuseDevice`, implements `ReplySink`):
  `ReadMessage(std::span<char> buffer)` returns a `RawMessage` over the
  buffer, split by `fuse_wire::SplitDeviceMessage`, which knows each
  opcode's header size; `Reply` writes `fuse_out_header` then `body` by
  one `writev`; `Notify(code, body)` writes a header with `unique` 0;
  `RegisterBackingFile` and `CloseBackingFile` are the ioctls. The read
  buffer is `max_write` plus 4 KiB, as libfuse's, allocated once.
  `SessionLoop::Drain` reads into a second buffer and copies a request it
  reads ahead into storage of its own size, so a drain never overwrites
  the bytes the request being served still points into.
- **`SessionLoop`** keeps its shape: poll the device and the extras, read,
  decode, dispatch, check the end. It also holds the requests' table
  (section 2.6), answers interrupts from it, and becomes the `Interrupts`
  and `KernelCache` it is today with a unique instead of a `fuse_req *`.
- **What the decoder sees is the same split for both transports,** which
  is the point: on `/dev/fuse` the three parts are consecutive in one
  buffer, over io_uring the kernel already separated them (section 2.4).

### 2.4 Under FUSE over io_uring

From `fs/fuse/dev_uring.c` and `include/uapi/linux/fuse.h` (Linux
v7.3-rc7; the feature is minor 7.42, Linux 6.14):

- **Setup.** dcfs grants `FUSE_OVER_IO_URING` in the INIT reply (only if
  offered, which needs `CONFIG_FUSE_IO_URING` and the `fuse` module's
  `enable_uring`: `docs/design.md:where-dcfs-is-going`), then submits
  `IORING_OP_URING_CMD` entries on a ring made with
  `IORING_SETUP_SQE128` (the command, `struct fuse_uring_cmd_req`, does
  not fit a 64-byte entry; `fuse_uring_cmd` refuses otherwise), on the
  `/dev/fuse` descriptor, with `cmd_op` `FUSE_IO_URING_CMD_REGISTER`,
  `qid`, and two buffers: a `struct fuse_uring_req_header` and a payload
  buffer of `max_write` bytes.
- **Queues.** The kernel has one queue per possible CPU and routes a
  request to the queue of the CPU its caller runs on
  (`fuse_uring_task_to_queue`); it uses the ring only once every queue has
  an entry (`is_ring_ready`), and `/dev/fuse` until then. Which io_uring
  instance registered an entry decides where its completions arrive, so
  "one ring per worker thread" (`docs/design.md:where-dcfs-is-going`)
  is a mapping of CPUs' queues onto workers, the transport's choice.
- **A request** completes the entry's command. Its
  `fuse_uring_req_header` holds the `fuse_in_header` in `in_out`, the
  opcode header in `op_in` (at most 128 bytes; empty for `LOOKUP`,
  `SYMLINK`, `UNLINK`, `RMDIR` and `REMOVEXATTR`, whose first argument
  has size 0: `fs/fuse/dir.c:fuse_lookup_init`, `fuse_symlink`,
  `fuse_unlink`, `fuse_rmdir` and `fs/fuse/xattr.c:fuse_removexattr`
  call `fuse_set_zero_arg0`), and
  `fuse_uring_ent_in_out` with `commit_id` (the unique) and `payload_sz`;
  the names and data are in the payload buffer
  (`fuse_uring_args_to_ring`). So the transport builds a `RawMessage`
  with no splitting.
- **A reply** is the same entry's `FUSE_IO_URING_CMD_COMMIT_AND_FETCH`
  with `commit_id`: the `fuse_out_header` goes in `in_out`, the body in
  the payload buffer with `payload_sz` (`fuse_uring_commit`,
  `fuse_uring_copy_from_ring`); the same command re-arms the entry for the
  next request. So the entry's buffers are the request's until its reply,
  which is exactly `RawMessage`'s lifetime rule; queue depth bounds the
  requests in flight (`docs/design.md:bounded-memory`).
- **What stays on `/dev/fuse`:** `INTERRUPT`, `FORGET` and
  `BATCH_FORGET` (`fuse_io_uring_ops` keeps the device's
  `send_forget` and `send_interrupt`), every notification, the backing
  ioctls, and every request until the ring is ready. So an io_uring
  dcfs reads the device too: `FuseDevice` is always there, and the ring
  transport is a second source and a second `ReplySink`.
- **7.46** (Linux 7.3) adds `FUSE_IO_URING_CMD_ADD_QUEUE`, buffer pools
  and zero copy (`FUSE_URING_ZERO_COPY`, `FOPEN_IO_URING_ZERO_COPY`):
  optimisations for later, behind the same interface.

### 2.5 Under coroutines

- A source is an awaitable: `co_await transport.Next()` yields a
  `RawMessage`. Over io_uring each registered entry is an outstanding
  completion; over `/dev/fuse`, a read on the ring
  (`IORING_OP_READ` of the device) or a worker's blocking read.
- A handler is a coroutine taking the decoded request and a
  `FuseRequest`; replying is synchronous for the device (a `writev`) and
  a submission for the ring (`COMMIT_AND_FETCH`). `FuseRequest` already
  owns exactly one reply and is neither copied nor moved
  (`docs/design.md:rules-that-hold-now-so-that-coroutines-need-no-redesign`
  says replies can be deferred).
- Nothing of this is built now (`docs/rules/design/no-interim-compromises.md`):
  today's code is the `/dev/fuse` transport and the synchronous
  dispatcher. What makes the later step small is that the decoder, the
  encoder, `RawMessage`, `ReplySink` and the ticket are already the
  shapes the ring needs, at no extra cost now.

### 2.6 Invariants the layer keeps

1. **One reply per request,** `none` for forgets; `FuseRequest`'s
   destructor still answers `ECOMM` to a request left unanswered, the one
   `ECOMM` dcfs sends.
2. **Every byte the decoder reads is inside the message;** every refusal
   is `EIO` plus an ERROR log (section 2.2).
3. **The INIT reply grants only offered flags,** and equals libfuse's for
   the same offer and the same `DirCacheFS` choices (section 4).
4. **An error reply has no body** and an error in `[1, 511]`.
5. **The table of requests** (`SessionLoop`): every request read and not
   yet answered, the one being served and those read ahead. An
   `INTERRUPT` marks its target there. With one thread that reads,
   dispatches and replies, the target is always in the table
   (section 1.8), so libfuse's `EAGAIN` path is not needed; an
   `INTERRUPT` naming no request in the table cannot come from a correct
   kernel: it queues an interrupt only for a request a daemon has read
   (`test/qemu/guest/kernel_facts_fuse_interrupt_test.cc`, (iii)
   `TheInterruptComesAfterItsRequestIsRead`) and takes it back when the
   request is answered ((ii) `AfterTheReplyNoInterruptIsReadable`). So it
   is dropped, with a WARNING once per run. This is the one deliberate
   departure from libfuse's observable behaviour: an interrupt of the
   second request read ahead is no longer bounced through `EAGAIN`
   (section 4.3). Once requests are read by more than one thread, or
   from both the device and the ring, a target can be read after its
   interrupt; that step must bring back a pending list (libfuse's) and
   is recorded as its open question, not designed here.
6. **The device's descriptor is the connection.** Closing it (after
   `SessionLoop::Run` returns) aborts the connection before
   `DirCacheFS::Destroy` runs, as `AbortConnection` does today, and
   `Destroy` runs only if INIT was answered; a `DESTROY` message runs the
   same end and marks it done.
7. **Signals:** `SIGHUP`, `SIGINT` and `SIGTERM` are blocked and read from
   a `signalfd` that `SessionLoop` polls beside the device (one more
   extra), and dcfs gives `SIGPIPE` a handler that does nothing, as
   libfuse did (its `do_nothing`, not `SIG_IGN`: a `SIGPIPE` then ends a
   wait with `EINTR`; corrected in slice e1, Product's ruling 2026-12-21).
   This closes the window of section 1.11 by construction: a pending
   signal makes the descriptor readable.

### 2.7 The accept/refuse rule fuse_wire implements, opcode by opcode

Written 2026-12-21 for row F2003 (russ: a table-driven reader, its struct
layouts and per-opcode grammar derived from each built kernel's uapi
header and fs/fuse, replaces the hand-written decoder later, behind the
same typed interface). This is the rule
`dcfs/fuse_wire.cc:DecodeDeviceMessage` implements (main `d5e150514`),
which the derived table must equal. Sizes are of
`include/uapi/linux/fuse.h` at protocol 7.46 (`//third_party/linux_uapi`;
`dcfs/fuse_wire.cc` asserts the version). Tests are in
`dcfs/fuse_wire_test.cc` unless named otherwise; "golden X" is case X of
`dcfs/fuse_wire_request_golden.txt` (`fuse_wire_golden_test`).

**Where message bytes are read** (slice d's `dcfs/session_loop.cc`).
One entry point decodes a message's body: `SessionLoop::Decode`, the
whole message as one contiguous span in, the request or the refusal out;
`ServeMessage` and the drain's look for an INTERRUPT (`Drain`) call it.
Everything else reads the 40-byte header alone, at fixed offsets
(`fuse_wire`'s `DecodeRequestHeader`): `ServeMessage` (the unique it
publishes, and the one a refusal answers), `ServeNext` (whether the
message served was an INIT). libfuse's read
(`fuse_session_receive_buf`) refuses a read shorter than the header, and
libfuse decodes INIT and DESTROY, handed to it whole after `Decode`
accepted them (`ProcessInLibfuse`).

**The header** (`fuse_in_header`, 40 bytes).

| Field | Rule | Pinned by |
| --- | --- | --- |
| (message) | at least 40 bytes | `AMessageShorterThanItsHeaderIsRefused` |
| `len` | equals the bytes read; no other bound | `AHeaderWhoseLenIsNotTheMessagesIsRefused` |
| `opcode` | INIT only before INIT; INIT refused after; an unknown one accepted, its body not read | `OnlyInitComesBeforeInit`, `AnUnknownOrUnservedOpcodeIsUnsupported` |
| `unique` | any | `TheHeaderIsDecoded` |
| `nodeid` | any | `TheHeaderIsDecoded` |
| `uid` | any | `TheHeaderIsDecoded` |
| `gid` | any | `TheHeaderIsDecoded` |
| `pid` | any | `TheHeaderIsDecoded` |
| `total_extlen` | 0 (dcfs grants no extension) | `AnExtensionIsRefused` |
| `padding` | not read | none |

**The body, one row per opcode.** Fit: "at least" reads the opcode
header by its prefix and ignores what follows (section 2.2); "exact"
takes the struct's size and reads what follows; "none" has no opcode
header. A name is the bytes up to and including the first NUL, possibly
empty (`AnEmptyNameIsAName`), with no maximum length and no check of its
bytes. After the last name or data nothing may follow
(`BytesPastTheLastArgumentAreRefused`). A cut-short opcode header is
refused for every opcode that has one (`EveryOpcodeHeaderCutShortIsRefused`,
`AnOpcodeHeaderCutShortIsRefused`, `EveryNamedRequestTakesExactlyItsNames`).

| Opcode | Opcode header | Bytes | Fit | Then | Cross-field rule | Pinned by |
| --- | --- | --- | --- | --- | --- | --- |
| LOOKUP | none | 0 | none | one name | | `NamedRequests`, `EveryNamedRequestTakesExactlyItsNames`, `ANameWithoutItsNulIsRefused` |
| FORGET | `fuse_forget_in` | 8 | at least | nothing | | `Forgets`, golden `forget_longer` |
| GETATTR | `fuse_getattr_in` | 16 | at least | nothing | `fh` only under `FUSE_GETATTR_FH` | `GetattrHasAHandleOnlyUnderGetattrFh`, golden `getattr_longer` |
| SETATTR | `fuse_setattr_in` | 88 | at least | nothing | `fh` only under `FATTR_FH`; `valid` as section 5e | `SetattrCarriesItsValues`, `AValidBitNoChangeNamesIsAnUnnamedChange`, golden `setattr_longer` |
| READLINK | none | 0 | none | nothing (ignored) | | `RequestsWithNoArguments`, golden `readlink_longer` |
| SYMLINK | none | 0 | none | two names: name, target | | `NamedRequests`, `EveryNamedRequestTakesExactlyItsNames` |
| MKNOD | `fuse_mknod_in` | 16 | exact | one name | | `MknodAndMkdirCarryTheUmask`, `EveryNamedRequestTakesExactlyItsNames` |
| MKDIR | `fuse_mkdir_in` | 8 | exact | one name | | `MknodAndMkdirCarryTheUmask`, `EveryNamedRequestTakesExactlyItsNames` |
| UNLINK | none | 0 | none | one name | | `NamedRequests`, `EveryNamedRequestTakesExactlyItsNames` |
| RMDIR | none | 0 | none | one name | | `NamedRequests`, `EveryNamedRequestTakesExactlyItsNames` |
| RENAME | `fuse_rename_in` | 8 | exact | two names: old, new | flags 0 | `RenamesAndLink`, `EveryNamedRequestTakesExactlyItsNames` |
| LINK | `fuse_link_in` | 8 | exact | one name | | `RenamesAndLink`, `EveryNamedRequestTakesExactlyItsNames` |
| OPEN | `fuse_open_in` | 8 | at least | nothing | | `Opens`, golden `open_longer` |
| READ | `fuse_read_in` | 40 | at least | nothing | | `Reads`, golden `read_longer` |
| WRITE | `fuse_write_in` | 40 | exact | data | data bytes = `size`, exactly | `AWriteCarriesItsData`, `AWriteWhoseSizeIsNotItsDataIsRefused`, `ALengthThatOverrunsTheMessageIsRefused`, `AGrownHeaderBeforeAPayloadIsRefused` |
| STATFS | none | 0 | none | nothing (ignored) | | `RequestsWithNoArguments` |
| RELEASE | `fuse_release_in` | 24 | at least | nothing | | `Releases`, golden `release_longer` |
| FSYNC | `fuse_fsync_in` | 16 | at least | nothing | `datasync` is bit 0 of `fsync_flags` | `SyncsAndFlush`, golden `fsync_longer` |
| SETXATTR | `fuse_setxattr_in`'s first 8 bytes (`size`, `flags`) | 8 | exact | one name, then the value | value bytes = `size`, exactly; the 16-byte `SETXATTR_EXT` form refused (never granted) | `SetxattrHasTheShortHeaderAndItsValue`, `ASetxattrWithNoValueHasNoData`, `TheGrantedLongSetxattrHeaderIsRefused`, `ALengthThatOverrunsTheMessageIsRefused` |
| GETXATTR | `fuse_getxattr_in` | 8 | exact | one name | | `AccessAndXattrs`, `EveryNamedRequestTakesExactlyItsNames` |
| LISTXATTR | `fuse_getxattr_in` | 8 | at least | nothing | | `AccessAndXattrs`, golden `listxattr_longer` |
| REMOVEXATTR | none | 0 | none | one name | | `NamedRequests`, `EveryNamedRequestTakesExactlyItsNames` |
| FLUSH | `fuse_flush_in` | 24 | at least | nothing | | `SyncsAndFlush`, golden `flush_longer` |
| INIT | `fuse_init_in` | 64 | at least | nothing | `flags2` joined only under `FUSE_INIT_EXT` | `ALongerInitIsReadByItsPrefix`, `InitJoinsFlags2OnlyUnderInitExt` |
| OPENDIR | `fuse_open_in` | 8 | at least | nothing | | `Opens`, `ALongerHeaderWithNothingAfterItIsReadByItsPrefix` |
| READDIR | `fuse_read_in` | 40 | at least | nothing | | `Reads`, `ALongerHeaderWithNothingAfterItIsReadByItsPrefix` |
| RELEASEDIR | `fuse_release_in` | 24 | at least | nothing | | `Releases`, `ALongerHeaderWithNothingAfterItIsReadByItsPrefix` |
| FSYNCDIR | `fuse_fsync_in` | 16 | at least | nothing | `datasync` is bit 0 of `fsync_flags` | `SyncsAndFlush`, `ALongerHeaderWithNothingAfterItIsReadByItsPrefix` |
| ACCESS | `fuse_access_in` | 8 | at least | nothing | | `AccessAndXattrs`, golden `access_longer` |
| CREATE | `fuse_create_in` | 16 | exact | one name | | `CreateAndTmpfile`, `EveryNamedRequestTakesExactlyItsNames` |
| INTERRUPT | `fuse_interrupt_in` | 8 | at least | nothing | | `AnInterruptNamesItsTarget`, `ALongerHeaderWithNothingAfterItIsReadByItsPrefix` |
| DESTROY | none | 0 | none | nothing (ignored) | | `RequestsWithNoArguments` |
| IOCTL | `fuse_ioctl_in` | 32 | exact | data | data bytes = `in_size`, exactly | `AnIoctlCarriesItsInput`, `AnIoctlWithNoInputHasNoData`, `ALengthThatOverrunsTheMessageIsRefused`, `AGrownHeaderBeforeAPayloadIsRefused` |
| BATCH_FORGET | `fuse_batch_forget_in` | 8 | exact | `count` entries of `fuse_forget_one` (16 bytes) | entry bytes = 16 * `count`, exactly | `Forgets`, `ABatchForgetWhoseCountIsNotItsArrayIsRefused`, `ABatchForgetOfNoForgetsIsEmpty`, `ALengthThatOverrunsTheMessageIsRefused` |
| FALLOCATE | `fuse_fallocate_in` | 32 | at least | nothing | | `FallocateAndLseek`, golden `fallocate_longer` |
| READDIRPLUS | `fuse_read_in` | 40 | at least | nothing | | `Reads`, `ALongerHeaderWithNothingAfterItIsReadByItsPrefix` |
| RENAME2 | `fuse_rename2_in` | 16 | exact | two names: old, new | | `RenamesAndLink`, `EveryNamedRequestTakesExactlyItsNames` |
| LSEEK | `fuse_lseek_in` | 24 | at least | nothing | | `FallocateAndLseek`, golden `lseek_longer` |
| COPY_FILE_RANGE | `fuse_copy_file_range_in` | 56 | at least | nothing | `len` clamped to `0xfffff000` (a conversion, not a refusal) | `ANarrowCopyIsClampedAndAWideOneIsNot`, golden `copy_file_range` |
| TMPFILE | `fuse_create_in` | 16 | exact | one name (read, ignored) | | `CreateAndTmpfile`, `EveryNamedRequestTakesExactlyItsNames` |
| COPY_FILE_RANGE_64 | `fuse_copy_file_range_in` | 56 | at least | nothing | `len` whole | `ANarrowCopyIsClampedAndAWideOneIsNot`, golden `copy_file_range_longer` |
| any other | not read | | | not read | answered ENOSYS | `AnUnknownOrUnservedOpcodeIsUnsupported` |

**Pinned by no test** (tests first, before the derived reader replaces
any of it): the header's `padding`, never read (a reader that refused a
nonzero one would differ); a name longer than 255 bytes, which the
decoder takes; a grown opcode header before a name (MKNOD, MKDIR,
RENAME, RENAME2, LINK, CREATE, TMPFILE, GETXATTR), which the decoder
reads as the name's first bytes and so refuses or misreads by the name
rule alone; a `len` above the kernel's largest message, bounded only by
the bytes read.

## 3. Kernel versions

- **The minimum, Linux 6.12, is protocol 7.41**
  (`git show v6.12:include/uapi/linux/fuse.h`). The minors by release:
  6.13 7.41, 6.14 7.42, 6.15 7.43, 6.16 and 6.17 7.44, 6.18 to 7.2 7.45,
  7.3-rc7 7.46. The tested kernels are 6.12, 6.18 and the latest (7.3.9)
  (`docs/rules/design/test-minimum-kernel.md`).
- **Dropped compat code:** every libfuse branch on a minor below 24 in
  decoding and encoding (sections 1.5 and 1.6), the "major above 7"
  second INIT, and the `ENOSYS` below minor 12 for notifications. dcfs
  refuses an INIT below 7.41 with `EPROTO` and an ERROR naming Linux
  6.12, instead of serving a kernel no test runs: the decoder assumes the
  layout of 7.41 and later.
  This narrows what works today (6.9 to 6.11 pass `DirCacheFS::Init`'s
  checks); the minimum is russ's ruling (2026-10-18), so the refusal
  follows from it.
- **The reply's minor** is the vendored header's, as libfuse sends its
  own; the kernel reads the daemon's minor only for checks below 24
  (`fs/fuse/inode.c:process_init_reply` stores it; `fs/fuse/dir.c`,
  `fs/fuse/file.c` and `fs/fuse/ioctl.c` test it below 24 only, Linux
  v7.3-rc7), so 45 or 46 changes nothing the kernel does.
- **What 7.x brings that dcfs wants:**
  - 7.42 (6.14): FUSE over io_uring, the coroutine transport (F333's
    option 3, now the only one: libfuse's own ring and its per-CPU
    threads never enter).
  - 7.45 (6.18): `COPY_FILE_RANGE_64`, which libfuse answers today and
    dcfs must from the first slice that dispatches (otherwise one `ENOSYS`
    round trip per connection, and a request count that moves).
    `NOTIFY_PRUNE`, to drop kernel inodes under memory pressure, worth a
    look for `docs/design.md:bounded-memory`.
  - 6.18 (no minor): `FUSE_DEV_IOC_SYNC_INIT`, an ioctl on the device
    before `mount(2)` that makes the mount wait for the INIT reply
    (`fs/fuse/inode.c:fuse_send_init`, Linux v7.3-rc7), so a refused INIT
    fails the mount instead of leaving a dead one. It needs INIT answered
    while `mount(2)` blocks, so a second thread at startup.
  - Already in 7.41, withheld by libfuse: `SETXATTR_EXT` with
    `FUSE_SETXATTR_ACL_KILL_SGID` (the kernel's own verdict for an
    access ACL's setgid removal, where dcfs reads `/proc` today:
    `DirCacheFS`'s `SetCapFsetidForAcl`), `FUSE_WRITE_KILL_SUIDGID` and
    `FUSE_OPEN_KILL_SUIDGID`.
  - Never: `FUSE_REQUEST_TIMEOUT` (7.43), a kernel abort on a timer
    (`docs/rules/style/no-timers.md`); dcfs leaves `request_timeout` 0.

## 4. Testing

### 4.1 Without a kernel

- **`fuse_wire_test`** (host test; `fuse_wire` links no kernel layer, so
  `tools/repo_shape.py`'s `host_tests_kernel_layer` check allows it):
  - Golden bytes per reply kind and per request kind, written as hex in
    a golden file under `dcfs/`, one case per line with its
    inputs. Cases: zero, infinite and whole-second timeouts; negative
    times; the largest `rdev`; names of length 1, 7, 8 and 255 (the
    padding); a dirent that just fits and one that does not; every
    `FOPEN_*` mapping; `COPY_FILE_RANGE` at and above the clamp.
  - Refusals: each malformed message of section 2.2 is `EIO`.
  - INIT: the reply for each recorded kernel offer (below) with
    `DirCacheFS`'s choices written out by hand, and the refusal of a minor
    below 41. That `DirCacheFS::Init` makes those choices, and refuses an
    offer without a required flag, is a guest test beside the
    forged-request harness, since `DirCacheFS` needs a backing.
- **Where the goldens come from: libfuse, while it exists.** A generator,
  `//dcfs/testonly:fuse_wire_golden_gen` (C++, `bazel run ... -- --write`,
  as `//tools:rules_gen` is run), drives libfuse's encoders through
  `fuse_session_custom_io` with a capturing `writev`, as
  `dcfs/fuse_request_channel_test.cc` does, and its decoders through a
  capturing ops table, and writes what it saw. A differential test,
  `fuse_wire_differential_test`, runs the same cases through both and
  compares; it links libfuse, so it is a `qemu_cc_test` (the kernel-layer
  check keeps libfuse out of host tests, and its list only shrinks).
  LGPL code in a test is fine: tests are not shipped.
  `//dcfs/testonly:fuse_wire_differential_test` is a small `qemu_cc_test`
  tagged `cpu:1`, `dcfs-host-sh` and `resources:memory:292`, none of them
  `manual`, so the history gate, which runs every test of the tree at the
  tip, runs it on every range (from the cache when its inputs did not
  change), and with it the check that both golden files are libfuse's
  (`dcfs/fuse_wire_golden.txt`, `dcfs/fuse_wire_request_golden.txt`). When
  libfuse
  leaves (slice g), the generator and the differential test go, and the
  goldens stay as the frozen record of libfuse's encoding.
- **The recorded INIT offers.** A kernel-facts guest test, beside
  `test/qemu/guest/kernel_facts_test.cc`'s raw server, reads the INIT
  request each tested kernel sends (6.12, 6.18, latest) and compares its
  flags, minor and `max_readahead` with a checked-in expectation per
  kernel. Those offers are the differential INIT test's inputs, so "the
  INIT reply is unchanged" is proven for the kernels the tests run, not
  for an invented offer.
- **The forged-request harness** (`dcfs/dir_cache_fs_test.cc`,
  `docs/rules/style/forged-request-harness.md`) already speaks wire bytes:
  `RequestMessage` builds a message and the reply is captured from
  `writev`. From slice d its `ProcessInMemory` feeds `SessionLoop`'s
  dispatch instead of `fuse_session_process_buf`, and its capture becomes
  a fake `ReplySink`: every one of its tests then runs the new decoder and
  encoder, with its test bodies unchanged. That is the largest single
  check of the change. (Its INIT offer names `FUSE_IOCTL_DIR`, an ioctl
  flag whose value is `FUSE_EXPORT_SUPPORT`'s; harmless, and worth
  correcting when slice e moves INIT.)

### 4.2 With a kernel

The guest suites run unchanged at every slice: the forged-request
harness, `kernel_facts_fuse_test`, `request_counts_test`
(`test/qemu/guest/request_budgets.txt`), `cancel_test_uml` and
`cancel_inventory_test_uml` (`test/qemu/guest/cancel.expected` and
`test/qemu/guest/cancel_inventory.expected`), the lifecycle and crash
suites, and xfstests. They must not move, because what the kernel sees
does not: the INIT reply is byte-identical (section 4.1), the set of
opcodes answered `ENOSYS` is the same, and every reply body is the same
bytes.

### 4.3 What could move, and why

- **The interrupt path** (section 2.6, invariant 5): an interrupt of a
  request that is not the first one read ahead is no longer answered
  `EAGAIN` and read again. A count of `INTERRUPT` messages could drop;
  no count of backing I/O depends on it. If
  `test/qemu/guest/cancel.expected` moves at slice d, this is the first
  suspect, and the trace must show it.
- **A forgotten `COPY_FILE_RANGE_64`** would add one `ENOSYS` round trip
  on 6.18 and latest: the dispatcher must handle both copy opcodes from
  slice d.
- **The mount:** the strace of `fds_never_paths_test` loses libfuse's
  mtab calls (`/etc/mtab`, `/run/mount/utab`, the `/bin/mount -f` exec);
  its `WithoutLibfuseMtab` exemption is deleted with them, which only
  narrows what the test accepts. `kMountLine` must stay identical.
- **`dcfs.fuse_opt`'s refusals:** `test/qemu/guest/lifecycle.sh`'s
  `fuse-opt-bad-rejected` expects exit 32 because `fuse_session_new`
  refuses the option; with dcfs's own parsing the refusal is a usage error
  (section 6, question 2). The test keeps asserting the refusal and that
  nothing was mounted; only the exit status it names changes.

## 5. The steps

Each slice lands green on its own, with the guest suites above. A slice
that changes no behaviour shows it by unchanged tests; one that adds a
behaviour or a check starts with its failing test. Sizes are guesses,
against the 800-line aim.

**a. The wire module beside libfuse.** `third_party/linux_uapi` (the
header, its README, `tools/licenses.json`), `//dcfs:fuse_wire` with its
types, encoders and decoders, the golden generator, `fuse_wire_test`, the
differential test, the INIT-offer kernel-facts test. No production code
uses it yet. Red first: the tests against a `fuse_wire` whose functions
return `absl::UnimplementedError`. Could break: nothing in production;
the header move could change which `fuse.h` a file sees (the
`static_assert` catches it). About 900 lines, so two commits: replies,
then requests and INIT.

**b. dcfs's own types at the `DirCacheFS` boundary.** `DirCacheFS`'s
methods take `fuse_wire`'s request types or dcfs structs instead of
`fuse_ino_t`, `fuse_file_info`, `fuse_entry_param`, `fuse_forget_data`
and `struct stat` plus `to_set`; `dcfs/fuse_ops.cc` converts libfuse's
arguments. No behaviour change: the unit suites and the forged-request
harness pass unchanged. Could break: a field lost in conversion (the
harness's wire-level replies catch it). Mechanical, wide (most of
`dcfs/dir_cache_fs.cc`'s signatures), so possibly two commits by op group.

**c. Replies through the encoder.** `FuseRequest`'s `Reply*` build their
bodies with `fuse_wire` and send them framed by libfuse
(`fuse_reply_buf`, `fuse_reply_err`), one op group per commit (entries
and attributes; open and create; directory entries; the rest).
`fuse_reply_write` stays until slice d for the copy opcodes, whose
32- or 64-bit body only libfuse's request knows. Red first: none (no
behaviour change); the differential test of slice a is the proof that the
bodies are equal, the harness that they arrive. Could break:
`dcfs/fuse_request_test.cc`'s `--wrap` of `fuse_reply_err` and
`fuse_reply_none` (it moves to wrapping `fuse_reply_buf`).
A hazard of the port (review of slice a, 2026-12-19): today
`FuseRequest::ReplyErrno(0)` is a success with no body
(`fuse_reply_err(req, 0)`), the reply of every successful UNLINK, FLUSH,
RELEASE and the like. Its wire form is `EncodeReplyHeader(unique, 0)`, not
an error reply: `ReplyError::FromErrno(0)` refuses 0 with InvalidArgument
(slice a, `FuseWireErrorTest.ZeroIsNoError`), so a one-for-one port of
`ReplyErrno` must split it into the success and the error path and not
pass a 0 through `FromErrno`.

**d. Decoding and dispatch.** `//dcfs:fuse_dispatch` replaces
`dcfs/fuse_ops.cc`; `SessionLoop` decodes each message after INIT with
`fuse_wire` and dispatches it, keeps the requests' table, answers
interrupts, and writes replies itself on `fuse_session_fd`; `INIT` (and
only `INIT`) still goes to `fuse_session_process_buf`.
`SessionLoop::DropAttributes` sends `INVAL_INODE` through the encoder.
The harness switches as in section 4.1. Red first: a decode test per
opcode family against the goldens, and a `SessionLoop` test of an
interrupt of a request read ahead (marked, not bounced). Pin in a
kernel-facts test the interrupt invariant of section 1.8 (after a reply,
no interrupt of that request is readable). Could break: interrupts
(section 4.3), the copy opcodes, a decode refusal on a real kernel's
message. Expected to be the largest slice; it cannot split by opcode
without both libfuse and dcfs owning interrupts at once. The umask of
`MKNOD`, `MKDIR`, `CREATE` and `TMPFILE` has one source: today
`FuseRequest::Caller` reads it from libfuse's request context and the backing
layer applies it (`Credentials::umask`); `DirCacheFS` never reads
`CreateRequest::umask` or `TmpfileRequest::umask`. When this slice decodes the
wire, `Caller()` takes its umask from the decoded request, never from both
(`DirCacheFSTest.CreateCarriesItsFlagsModeAndUmask` pins the effect).

*As built (2026-12-21; ruled by Product the same day).*

- **The line after slice d.** libfuse reads the device
  (`fuse_session_receive_buf`, into its malloc'd `fuse_buf`, which
  `SessionLoop` frees) and answers INIT and DESTROY; dcfs decodes every
  other message, keeps the requests' table and the interrupts,
  dispatches, and writes the replies and `INVAL_INODE` itself.
- **INIT and DESTROY both stay libfuse's** (not INIT alone, as the step
  first said), so that libfuse's session state keeps its exact rule with
  no flag of dcfs's: every DESTROY message runs `destroy`, sets
  `got_destroy` and clears `got_init`, and replies OK; a later INIT is
  accepted (`got_init` 0) but `got_destroy` stays set; and
  `fuse_session_destroy` runs `destroy` only when
  `got_init && !got_destroy`, that is, when INIT was answered and no
  DESTROY came (3.18.2 `lib/fuse_lowlevel.c:_do_destroy`, `_do_init`,
  `fuse_session_destroy`). libfuse's ops table keeps `init` and `destroy`
  only. `SessionLoop` mirrors the decoder's state: kInitialized once an
  INIT is answered, kAwaitingInit after a DESTROY, so everything but
  INIT then gets `EIO`, as libfuse gives it. A characterisation test
  pins it: DESTROY then `fuse_session_destroy` runs `Destroy` once;
  INIT answered and no DESTROY, once; no INIT answered, never. Slice e
  takes INIT and DESTROY together and brings the flag into dcfs.
- **The INIT reply stays byte-identical.** With its ops table cut to
  `init` and `destroy`, libfuse no longer turns `READDIRPLUS` and
  `READDIRPLUS_AUTO` on by default (its `LL_SET_DEFAULT` reads
  `se->op.readdirplus` and `se->op.readdir`; the lock, flock and splice
  defaults read ops dcfs never filled). `DirCacheFS::Init` already
  grants `READDIRPLUS`; it now grants `READDIRPLUS_AUTO` itself, when
  offered. The INIT goldens of `fuse_wire_differential_test`, made with
  the cut table, show the reply unchanged.
- **Interrupts, today and after.** Today (libfuse 3.18.2,
  `find_interrupted`, `check_interrupt`): an INTERRUPT of the request
  being served marks it; one of a request read ahead goes on libfuse's
  list, and the next message libfuse begins either is its target
  (marked) or answers the list's oldest entry `EAGAIN`, which the kernel
  queues again at once (`kernel_facts_fuse_interrupt_test.cc` (iv)); one
  of a request not yet read, or already answered, cannot be read ((iii),
  (ii)). Each bounce costs one message served, and the drain begins none
  (it hands libfuse only INTERRUPTs), so the bounce cannot spin without
  blocking: it is no candidate for F3000's hang. After the switch the
  table marks the target when the INTERRUPT is read, no `EAGAIN` is
  written, and an INTERRUPT naming no request in the table is dropped
  with a WARNING once per run (section 2.6, invariant 5).
  `SessionLoopDrainTest.AnInterruptOfARequestReadAheadMarksIt` pins it.
- **Decode refusals** are answered `EIO` (a FORGET or BATCH_FORGET gets
  no reply, having none to get) with an ERROR once per opcode per run;
  section 2.2 says which headers are read by their prefix. A refused
  INIT, answered `EIO`, leaves the session awaiting one: `SessionLoop::Run`
  ends with `EPROTO`, as for an INIT libfuse refuses, and the mount helper
  is not told that dcfs is serving
  (`SessionLoopOnInitTest.NeverRunsForAnInitTheDecoderRefuses`).
- **A refused header** (a `len` that is not the bytes read) is answered
  nothing, with an ERROR once per run: the kernel's `len` is always the
  message's (`fs/fuse/dev.c:fuse_copy_args`), so the message is none the
  kernel framed and its unique names no request it waits on
  (`SessionLoopRefusalTest.AMessageWithARefusedHeaderIsAnsweredNothing`).
- **The table** loses every message `SessionLoop::ServeMessage` serves,
  whatever it is (an INIT or DESTROY read ahead included), and `Run`'s
  OK end checks it empty (a `RET_CHECK`, never a crash).
  `ServeMessage` also publishes the header's unique in
  `Context::request_unique` around the serve, so the request a handler
  begins and `Interrupts::Begin` take one value.
- **CUSE_INIT** is answered `ENOSYS` (libfuse: `EIO`): a fuse mount's
  kernel never sends it.
- **The minor floor until slice e.** INIT stays libfuse's, so its rule
  applies (3.18.2 `lib/fuse_lowlevel.c:_do_init`): a major below 7 is
  refused `EPROTO`, a major above 7 gets libfuse's version and a second
  INIT is awaited, and any minor of major 7 is accepted. Then
  `DirCacheFS::Init` refuses an offer without `POSIX_ACL`, `DONT_MASK` or
  `HANDLE_KILLPRIV_V2`, the last added at 7.33 (Linux 5.11), so kernels
  of minors 33 to 40 are served until slice e refuses below 41. The
  decoder's sizes hold for them: from 7.33 to 7.41 no request struct it
  reads changed size (`git diff v5.11 v6.12 -- include/uapi/linux/fuse.h`:
  `fuse_setxattr_in` grew behind `FUSE_SETXATTR_EXT`, which dcfs never
  grants, and `fuse_init_in`, which libfuse reads).
- Section 1.12's table gives each libfuse behaviour's disposition.

**e. The read loop, INIT and signals.** `SessionLoop` reads with
`FuseDevice::ReadMessage` into its own buffers (section 2.3), answers
INIT with `DirCacheFS::Init`'s `InitReply`, refuses a minor below 41,
and waits on a `signalfd` instead of libfuse's handlers; libfuse is left
only for the mount (`fuse_session_new`, `fuse_session_mount`,
`fuse_session_fd`) and never sees a message. `dcfs/fuse_ops.cc`'s
`std::bit_floor` refusal and `DirCacheFS::Options::max_read` go. Red
first: the INIT goldens for the recorded offers (the new reply must equal
libfuse's), a refusal test, `SessionLoop` tests for `ENODEV` (OK),
`ECONNABORTED` (an error), `EAGAIN` (poll again), and a signal pending
before the first poll (the loop ends: today's window, section 1.11).
Could break: every count, if the INIT reply differs, which the goldens
rule out first; the drain's buffers (section 2.3). Slice e also takes
DESTROY from libfuse with INIT, and with it the flag that keeps
`Destroy` to libfuse's rule (section 5d, as built).

SETATTR's `valid` word, decided in slice d (2026-12-21, Product): a bit
`AttrChanges` does not name sets `AttrChanges::unnamed_bits`, except
`FATTR_FH` (the handle) and `FATTR_LOCKOWNER` (dropped, as libfuse drops
it). That is libfuse's bit 12, which it passes on, and every bit above
11 (the highest `FATTR_*`, `FATTR_KILL_SUIDGID`:
`include/uapi/linux/fuse.h`, Linux v7.3-rc7), which libfuse masks off and
no kernel sends today. So a request naming a change dcfs does not make is
never one that sets nothing, and runs no `chown(-1, -1)`. It differs from
libfuse only for bits 13 to 31. Nothing is logged for such a bit (a
kernel that sends one would send it on every such SETATTR, and dcfs's
answer is already the safe one).
`FuseWireDecodeTest.AValidBitNoChangeNamesIsAnUnnamedChange`
(bits 12 and 20) and the request golden `setattr_kill_sgid` pin it;
`DirCacheFSTest.OnlyANoChangeSetattrRunsTheChown` stays its oracle
through the forged harness.

**f. The mount.** `//dcfs:fuse_mount` opens the device and mounts;
`BuildMountOptions` sorts `dcfs.fuse_opt` into kernel options and flags
as section 6 settles; `dcfs/main.cc` holds the device's `FileDescriptor`, and
`AbortConnection`'s `dup2` becomes closing it. libfuse is no longer
linked into `//dcfs:main`. Red first: `BuildMountCall` against
`test/qemu/guest/fds_never_paths_test.cc:kMountLine` (source, type,
`MS_NOSUID|MS_NODEV`, the data string in libfuse's order) and the
option-sorting tests. Could break: the mount's flags or data (the
strace golden), `test/qemu/guest/lifecycle.sh`'s exit status (section 4.3),
`dcfs/mount_dcfs_test.cc`'s option cases. With the link gone,
`//tools:gpl_link_test` fails on the four libfuse and numactl rows of
`tools/licenses_violations.txt` (a row whose violation no longer occurs
fails: `docs/rules/licenses/gpl-no-linking.md`), so they leave in the
same commit; that failure is this slice's evidence that the link ended.

**g. libfuse and numactl leave the build.** The forged-request harness's
session setup, `dcfs/session_loop_test.cc`, `dcfs/fuse_request_test.cc`
and `dcfs/fuse_request_channel_test.cc` lose their libfuse sessions (the
channel test's purpose, a real `fuse_req_t` whose reply fails, becomes a
fake `ReplySink` that fails); `dcfs/testonly` and `test/qemu` targets drop
`@libfuse`; the guest tests that include `"fuse_kernel.h"` use the
vendored header; `MODULE.bazel` drops `bazel_dep(name = "libfuse")` and
the numactl override; `third_party/numactl` goes; liburing stays (the
xfstests programs use it). `tools/licenses.json` loses its libfuse
entries, `tools/banned_symbols.txt` its `libfuse+` allow lines,
`tools/approved_settings.txt` its libfuse environment lines (as section 6
settles), `tools/host_tests_kernel_layer.txt` and `tools/repo_shape.py`'s
`host_tests_kernel_layer` their definition of the kernel layer as libfuse
(and `tools/BUILD.bazel`'s `host_kernel_layer_fixture`). The docs that
describe libfuse (`docs/design.md`, `docs/licenses.md`,
`docs/maintainability.md`, `docs/style.md`, and the rule texts through
`docs/rules/design/_sections.md` and `//tools:rules_gen`) are
updated in the slice that changes what they describe, and
this slice sweeps the rest. Red first: nothing new; it deletes test
scaffolding whose subject left in slice f, and the harness keeps its test
bodies. Could break: a guest test that still includes the sysroot's
`<linux/fuse.h>` and needs a 7.45 constant (the build says so).

F1630 (distrust while the dead connection lives) changes `SessionLoop`'s
extras and `dcfs/main.cc`'s start at the same time; whichever lands second
rebases, and neither depends on the other.

## 6. Risks and questions

Risks the steps carry:

- **An INIT reply that differs** moves every count; the goldens of
  recorded offers come first (slice e) for that reason.
- **The interrupt departure** (section 2.6, invariant 5) is deliberate
  and only safe single-threaded; the io_uring step must revisit it.
- **The header switch** can silently pick the older sysroot header in a
  target that misses the dependency; the `static_assert` in
  `//dcfs:fuse_wire`'s header catches it only where that header is
  included.
- **libfuse's mtab update goes.** Root's `mount(8)` and `umount(8)` read
  mountinfo; `utab` matters for user mounts and `x-` options, neither of
  which dcfs uses. The umount helper finds dcfs by type
  (`umount.fuse.dcfs`), not by `utab`.

Decided here by a rule, not asked: no `fusermount3` fallback and no
`/dev/fd/N` mount point (`docs/rules/design/root-required.md`); splice
stays off (it already is); the minor floor 7.41 (section 3); no
`allow_root`, `auto_unmount` (already refused), `blkdev` or `io_uring`
options (they configure libfuse, which is gone).

Both questions below are decided (russ, 2026-12-19):

1. `FUSE_KERN_DEVICE` is dropped (he chose "Drop it"): dcfs always opens
   `/dev/fuse`.
2. `dcfs.fuse_opt` is removed: "Yes, remove fuse_opt. It's not used
   today". The design without libfuse as a reference has no
   pass-through: the standard mount flags (`ro`, `nosuid`, `nodev`,
   `noexec`, `noatime` and the like) arrive as ordinary mount options
   and the helper turns them into mount flags, refusing by name one it
   does not know; dcfs computes the FUSE options a mount must carry
   (the device descriptor, the root's mode, the owner's ids) and sets
   `allow_other` and `default_permissions` itself. An old fstab line
   with `dcfs.fuse_opt` gets the helper's "Unknown option" refusal.
   Slice f carries this; `tools/approved_settings.txt` loses both rows.

The questions as they were asked:

Questions for russ, both about settings libfuse brought in
(`docs/rules/design/knobless.md`: a setting needs his approval):

1. **`FUSE_KERN_DEVICE`.** russ approved it on 2026-12-10
   (`tools/approved_settings.txt`: "the user may need it (a container
   with the device elsewhere)"), but it exists only because
   `lib/mount.c:fuse_mount_sys` reads it. Without libfuse it is gone
   unless dcfs reads it itself. Options: (a) dcfs's mount reads
   `FUSE_KERN_DEVICE` as libfuse did, the row's text changes to name
   dcfs; (b) drop it, dcfs always opens `/dev/fuse` (knobless; a
   container can bind-mount the device there). Recommendation: (b), since
   a bind mount does what the variable did and the setting goes away.
2. **What `dcfs.fuse_opt` accepts.** Today any option libfuse knows
   (row: "unreviewed, seeded 2026-12-10"). Options: (a) the kernel's own
   options and flags that libfuse forwards (section 1.1's lists, minus
   `allow_other` and `default_permissions`, which dcfs adds itself), each
   other name refused as a usage error that names it (exit 1, as
   `default_permissions` is today), before anything is opened; (b)
   forward anything to `mount(2)` and let the kernel refuse it (a
   failed mount, exit 32 as today). Recommendation: (a): the refusal says
   which option is wrong, nothing is mounted or opened first, and the
   accepted set is the one that worked before;
   `test/qemu/guest/lifecycle.sh` then expects exit 1 for
   `bogus_option_xyz`.

## 7. What this unblocks

- **F440 and F439 close:** libfuse's and libnuma's rows leave
  `tools/licenses_violations.txt` with slice f, and `third_party/numactl`
  goes with slice g. F437's policy then has only the glibc rows (F438)
  left.
- **FUSE over io_uring and coroutines** (F333's option 3,
  `docs/design.md:where-dcfs-is-going`): the ring transport is a second
  `ReplySink` and message source over the same `fuse_wire`; no libfuse
  ring, threads or libnuma to work around.
- **Kernel features libfuse withheld** (section 3): the setxattr ACL
  verdict, the kill-suid flags, `SYNC_INIT` on 6.18 and later,
  `NOTIFY_PRUNE`; each a row of its own after slice g, none part of F440.
- **FUSE_STATX** (plan step 25.40) needs no libfuse op once the dispatcher
  is dcfs's; it stays `ENOSYS` until then.
- **F1597's note** (`docs/plan/notes/fuse-connection-handover-2026-12-19.md`)
  needed F440 to resume a connection (its section 2.5: libfuse cannot
  skip INIT). russ dropped the keeper and availability as goals on
  2026-12-19 (F1597 closed, F1630 instead), so nothing here is built for
  it; `Negotiated` being a plain value is all a handover would have
  needed from this layer, and it costs nothing.
- **F1630** is independent: it reads `/sys/fs/fuse/connections`, not
  libfuse, and only shares files with slices d to f.
