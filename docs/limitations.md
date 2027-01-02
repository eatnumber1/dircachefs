<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Limitations

Where dcfs behaves otherwise than the filesystem it serves, and what it does
not do. The [manual](manual.md) says how to run it.

## Access that does not go through dcfs

- **Exclusive access to the backing tree is required.** Everything that
  changes the backing tree must go through dcfs. There is no fanotify
  watch and no time-based revalidation. Changes made behind dcfs's back
  are unsupported: dcfs notices them only when a syscall it makes anyway
  reveals them (when it reopens an object by handle, or lists a
  directory), then logs a warning and adopts what it sees. Anything
  answered purely from the cache, or from the kernel's caches, notices
  nothing and stays stale until the cache is wiped and the kernel's caches
  dropped (an unmount): their entries and attributes do not expire.
- **The kernel's caches are not invalidated** when dcfs does notice an
  out-of-band change. The kernel keeps serving attributes and dentries it
  already has until it evicts them: they do not expire, so a stale one may
  be served until the unmount. This is a deliberate decision: sending
  invalidations safely needs a separate notifier thread, and out-of-band
  changes are unsupported anyway.
- **inotify and fanotify on the mount see only changes made through the
  mount.** A change made on the backing raises no event on the mount, as
  the exclusive-access rule above implies.
- **A mount below the source is not served, and a btrfs subvolume is a stub.**
  dcfs reads the backing through a non-recursive clone of SOURCE's mount, so a
  mount below SOURCE shows the directory it covers, never the mounted
  filesystem (see [Instances, trees and
  boundaries](manual.md#instances-trees-and-boundaries)): bind the filesystem
  you want over that name of the dcfs mount. The clone is made at the start
  from what SOURCE's mount is then, which has three limits.
  - Its per-mount flags are SOURCE's as they are at the start. A later bind
    remount of SOURCE's mount (`mount -o remount,bind,ro`, `noatime`) is not
    seen. A remount of the filesystem itself is seen where it makes it
    read-only, and where it makes it writable again; but if SOURCE was mounted
    read-only when dcfs started, dcfs stays read-only until it is started
    again. The access-time policy that such a remount sets
    (`mount -o remount,noatime`) is not seen: it is of SOURCE's mount alone.
  - A bind of SOURCE over itself with an idmapped mount (`mount_setattr` with
    `MOUNT_ATTR_IDMAP`), made after dcfs opened SOURCE and before it made
    the clone, is not noticed: dcfs then serves the mapped owners that the
    mount it holds does not show. A bind with other mount flags is noticed and
    refuses the start. The race is known and accepted
    (`dcfs/backing_test.cc`: `ACloneOfAnIdmappedBindOverTheSourceIsAccepted`).
  - On Linux before 6.15 an idmapped mount does not show how it maps ids. So if
    SOURCE is on one there, the first start after each reboot, and after each
    new mount of SOURCE, makes dcfs read the owner, mode, size and xattrs of
    each file again when they are next used, though the mapping may be the
    same.

  A btrfs subvolume is not a mount, so it is in the clone, and all objects
  of a FUSE mount share one `st_dev`: so dcfs shows it as a **stub**, an
  empty directory that is a mount point for what you bind over it, and
  serves nothing behind it. This is what a stub is, as the code makes it:
  - **Identity.** The inode number (`st_ino` and `d_ino`) is 2^63 plus the
    subvolume's tree id; the NFS generation is 32 bits of a hash of its uuid,
    never 0. Both are derived from the subvolume, stored nowhere, so they are
    the same across restarts, relistings and a cache wipe, and an NFS handle of
    a subvolume still works after a wipe. The native filesystem differs: its
    `getdents` gives the tree id as `d_ino` and the root's `st_ino` is 256
    (`kernel_facts_btrfs_subvol_test`), so on dcfs both numbers differ from the
    native filesystem's. dcfs refuses with `ENOTSUP` a subvolume whose tree id
    is 2^62 or more, and any object whose backing inode number is 2^63 or more
    (2^62 on ext4, xfs and btrfs, whose nodeids are 2^62 plus the number).
    A 32-bit program built without large-file support cannot list a directory
    that holds a stub: the kernel's compat `getdents` returns `EOVERFLOW` for
    the inode number (`fs/readdir.c:compat_filldir`, Linux v7.3-rc7).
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
  - **The descriptor is held until dcfs stops**, not only while the kernel holds
    the stub, so that a scan that stats the subvolumes does not spin the disks
    up once the host has evicted their inodes (`unbound_subvolume_idle_test`).
    Cost: one descriptor and one inode in memory for each subvolume dcfs has
    handed out; dcfs raises its open-file limit at the start (to `fs.nr_open`,
    or the hard limit), and the held written files leave at least 16384
    descriptors of it for these. **A snapshot deleted behind dcfs's back keeps
    its space allocated until dcfs next stats that name, or until its next sync
    point finds its descriptor unlisted and dead** (`DirCacheFS::SweepPins`,
    which reads no disk, run by the first request after each
    `vm.dirty_writeback_centisecs`; with the kernel's periodic writeback off,
    only at a sync point a dirty entry drives): btrfs frees a deleted
    subvolume's tree only when its last inode is gone
    (`fs/btrfs/inode.c:btrfs_del_inode_from_root` adds it to the dead roots
    then, Linux v6.18). Until then, an unlisted subvolume's descriptor is held;
    a live one's is kept.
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
    remount, never another object's (`formal/README.md`, "The identity model").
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
    "Ioctls" item of `docs/design.md`. A subvolume made
    on the backing in a directory dcfs has not listed is seen at the next
    lookup or listing; in a directory it has already listed (complete in the
    cache) it is an out-of-band change, unseen until the cache is wiped
    (`subvolume_test`: `ASubvolumeMadeWhileRunningIsSeen`). A deleted one is
    gone at the next `stat`, as above.
- **A case-insensitive or encrypted directory is not served.** In a directory
  with `chattr +F` one file answers to many names, and in one encrypted with
  fscrypt the names change when its key is added or removed, with no sign of it.
  A cache of names would answer wrong for both, so dcfs refuses them
  (`refused_directories_test`; `WhyNamesCannotBeKept` in `dcfs/backing.h`).
  - Such a directory below SOURCE is a stub, as a btrfs subvolume is:
    everything inside it fails with `ENOTSUP`, a rename of it with `EXDEV` and
    its `rmdir` with `EBUSY`. dcfs logs an ERROR that names it. Bind the
    directory itself over its name to use it. The stub's inode number is dcfs's
    own, its NFS handle is `ESTALE` after the cache is deleted, and its
    attributes are those of the last listing.
  - As SOURCE it fails the mount.
  - A cache of dcfs 0.4.0 or older may hold such a directory as any other, and
    answers from what it holds. `fsck.dcfs --with-source -y` mends that, as
    does deleting the cache.
  - An encrypted file or symlink that was moved out of its directory is served
    as any other. dcfs may have the target of the symlink as it was with the
    key, or without.
  - A filesystem that is case-insensitive as a whole, such as vfat, is refused
    only if its `FS_IOC_GETFLAGS` says so (`FS_CASEFOLD_FL`).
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
- **A program just written may be "Text file busy" for a moment, on some
  sources.** Linux starts no program whose file is open for writing. Where
  the kernel does not grant passthrough, or the source is NFS or a filesystem
  that dcfs serves the generic way (it says so at the start), dcfs itself holds
  a file open for writing until it hears that the last writer has closed it,
  which the kernel tells it only after that writer's `close` has returned. In
  that moment, starting the program from the source's own path, not through
  dcfs, fails with `ETXTBSY`; a moment later it starts. Elsewhere it
  starts at once, as without dcfs.
  On those sources each file open for writing also takes two of the daemon's
  file descriptors, not one, so where dcfs cannot raise its limit of open files
  (in a container, say; it warns at the start), half as many files can be open
  for writing.

## Starting, stopping and unmounting

- **An unmount that does not go through the unmount helper does not wait for the
  daemon.** The kernel does not wait for the daemon of a plain FUSE mount (it
  sends FUSE_DESTROY and waits for the answer only for `fuseblk` and virtiofs:
  `fs/fuse/inode.c:fuse_conn_destroy`, `fs/fuse/inode.c:fuse_init_fs_context`
  and `fs/fuse/virtio_fs.c:virtio_fs_ctx_set_defaults`, Linux v7.3-rc7), so
  `umount -i`, `fusermount -u`, a program calling `umount2`, a plain
  `umount PATH` without the optional `umount.fuse` link (see
  [Installing](manual.md#installing)), and an installation without any link
  return while the daemon is still closing the cache database, for a moment. A
  `mount` of the same instance in that moment fails with
  `Cache database ... is in use by another dcfs process` (exit status 32), and
  for a mount that `local-fs.target` requires (any fstab line without `nofail`)
  a failed start at boot or restart sends systemd to emergency mode. Wait until
  the daemon has let go of its database (`flock <the cache database> true`
  blocks until then; Ctrl-C ends the wait) before mounting. `umount.fuse.dcfs`
  removes the race for the unmounts that use it (systemd's mount units,
  `umount -c`, and plain `umount` with the `umount.fuse` link).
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
  again. The daemon will not touch the database again. A daemon that stops in
  order lets go of its database before it exits, and a start after the
  helper's return finds it free.
  Without `fusectl`, then, a mount of the same cache database started right
  after an unmount can find the earlier daemon still finishing and fail with
  "cache database ... is in use by another dcfs process"; run the mount again
  once it has exited. The helper needs `fusectl` mounted at that path (the
  daemon mounts its own), and systemd mounts it there whenever the fuse module
  loads. The limitation goes
  when the kernel can tell the daemon to finish before `umount` returns
  (`docs/plan/notes/kernel-patches.md`, patch 6).
- **A mount started while the daemon of an earlier mount with the same device
  number is still shutting down waits for it.** For that long nothing is
  mounted at the mount point, and `mount` does not return. Ctrl-C ends the
  `mount` command and leaves the daemon waiting: it holds its cache database
  until the earlier daemon exits, then ends without mounting anything. `kill`
  it to end it at once.
- **A daemon that dies in the instant before its mount appears leaves a dead
  mount, and `mount` succeeds.** The daemon starts to serve first, and `mount`
  attaches the mount as its last step without asking the daemon again. It is
  as if the daemon had died just after: the mount answers
  `Transport endpoint is not connected` until you unmount it. A start that
  fails in any other way leaves nothing mounted.
- **dcfs aborts if it is refused `CLOCK_REALTIME`.** Each log line takes its
  time from Abseil, which ends the process when that read fails. No kernel dcfs
  runs on refuses it; a seccomp policy of the administrator's could.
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
- **A dcfs that is killed right after its cache's disk failed says nothing of
  it.** When a write of the cache fails, dcfs records that in `/run/dcfs` and
  stops, and no mount takes the cache before a reboot (see "When the cache's
  disk fails" in the manual). If it is killed before the record is made, or
  `/run` cannot be written, the next mount takes the cache as after any crash.
  A power loss may then take away what that mount recorded, and leave the cache
  stale. The kernel log has the disk's error: reboot before you mount again.
  The record names the cache by its path, so a cache that is moved to another
  path before the reboot is not refused either.

## Serving requests

- **Single-threaded.** dcfs serves one request at a time, so a request that
  has to wait for a disk to spin up delays every other request, including
  ones the cache could answer. The coroutine and io_uring design that
  lifts this is future work.
- **Interrupting a request is prompt only between backing syscalls.** A signal
  to a process waiting on dcfs (Ctrl+C, `timeout`, even `kill -9`) ends only a
  listing's reading of further files' attributes: the listing gets the entries
  that dcfs has, at least one, as a short listing (the next `getdents`
  continues), as the kernel's own `getdents` does. No call fails with `EINTR`,
  as none does on a local disk: a change, an open, a `stat` or an `fsync` is
  finished and gives its own result, also for a killed program, which waits for
  it. That may be long for a backing syscall blocked in the kernel (a disk
  spinning up, a hung network mount, a long `fsync`). A `copy_file_range` on
  ext4 ends at a signal with what it has copied, as natively, but only after
  each 8 MB. On other filesystems dcfs hands it to the kernel whole: where the
  blocks cannot be shared (an offset that is not a block's start, or a
  filesystem made without reflinks) it copies up to 2 GB before it ends, which
  natively a signal ends too. See docs/design.md, "Cancellation".
- **A kill does not end a trim.** A `FITRIM` (`fstrim`) through dcfs runs to its
  end even if the program that asked for it is killed, which ends a native one
  soon, and every other request waits for it. To be able to stop it, run
  `fstrim` on the backing filesystem itself. Row F1485 is to mend both, but for
  one case: if another signal comes before the kill, as when Ctrl+Z stops
  `fstrim` first, the kernel does not tell dcfs of the kill, and the trim still
  runs to its end.
- **A first listing may begin again if many go on at once.** Each request of a
  directory's first listing reads a part of the names, and the next goes on from
  there. dcfs keeps such places in memory, 128 MB of them together: past that it
  drops the one that was left the longest ago, and that directory is read from
  its start. So only programs that list many large directories in turns may keep
  each other from the end. A place is also dropped when the directory is found
  changed behind dcfs. The place of a listing that nobody goes on with stays in
  memory until then, or until the kernel forgets the directory.
- **A backing filesystem that stops taking writes holds the whole daemon.**
  With the backing filesystem frozen (`fsfreeze -f`, an LVM or storage
  snapshot, a hung network mount), a change through dcfs blocks in its
  backing syscall, and since dcfs serves one request at a time, so does
  every request behind it, a read of cached state included: nothing is
  served until the thaw, and a signal to the waiting process cannot help (the
  daemon is inside the syscall; the interruption points before it have
  passed).
  Measured (`fault_freeze_test`, `test/qemu/README.md`): while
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
- **Filesystem coverage.** ext4, xfs and btrfs are all exercised by the
  test suite. ZFS is refused until it supports
  `FS_IOC_GETFSUUID`.

## Durability and failing disks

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
  backing file's page cache), with nothing below dcfs synced.
  `mount -o remount,ro` through mount(8) runs `mount.fuse.dcfs`, which
  syncs (see "Remounting"); `fsync`, `sync(2)` and `DCFS_IOC_SYNC`
  reach the backing too (see "Making a dcfs mount
  durable"), and dcfs's own sync points are unaffected. xfstests'
  generic/474 fails on the syncfs, and generic/622 on its case of an
  access time under `lazytime`. Closing it needs the kernel:
  `fc->sync_fs` set for a `/dev/fuse` mount of a privileged server (the
  kernel withholds it because an untrusted server could stall `sync(2)`:
  2d82ab251ef0, v5.14), which would carry both. The contract and these
  exceptions are `formal/app_sync.tla`'s. Linux 7.4 has what it needs: the flag
  `FUSE_HAS_SYNCFS`, for a server that had `CAP_SYS_ADMIN` in the initial user
  namespace when it opened `/dev/fuse`. dcfs does not ask for it yet.
- **Without passthrough, `DCFS_IOC_SYNC`, and on most kernels `sync(2)`,
  may miss what a program wrote through a shared `mmap` it still holds.**
  They can return before those pages reach the backing filesystem, so a
  power cut just after loses them. `fsync` or `msync(MS_SYNC)` of the file
  is not affected, nor is anything written with `write(2)`. dcfs runs
  without passthrough for a backing that is an overlayfs on another
  overlayfs, for files of a FUSE filesystem inside the backing, on a kernel
  built without `CONFIG_FUSE_PASSTHROUGH`, and for a file the kernel had no
  memory to register; never otherwise for ext4, xfs or btrfs. For
  `sync(2)`, the kernel starts writing the pages to dcfs and does not wait
  (FUSE is left out of the wait from v6.19, f9a49aa302a0 and 76f9377cd2ab,
  and in 6.18.68; before 6.16 it waited only until the WRITEs were queued;
  6.16, 6.17 and the first 6.18 releases do wait); the ioctl does not start
  it, on any kernel (`kernel_facts_sync_calls_test`).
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
- **On a failing disk, `stat` may not find a name that `ls` shows.** A backing
  filesystem can report an error for a create whose name it made all the same.
  The program gets that error, and mostly the next `stat` finds the name, as
  natively. But nothing repeats the call for a socket's `bind(2)`, for a create
  that nfsd makes for an NFS client, or for a caller outside dcfs's pid
  namespace, and an overlayfs whose upper layer is on dcfs keeps the name as
  absent itself. `stat` then says `ENOENT` until something creates the name
  again, on an overlayfs until the kernel lets go of its entry. The name is on
  the backing filesystem.
- **On NFS, a listing on a failing disk leaves out names like dcfs's own.** dcfs
  names a removed file that is still open `.dcfs-removed-...` there. When a read
  fails in a listing, it cannot check whether such a name is its own, so a file
  of yours whose name begins like that is missing from the listing, unless the
  cache already knows it.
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
- **A backing device that fails is met, not hidden, but a lost write can
  leave a stale size until a restart.** When the backing device fails reads
  or writes, a change through dcfs returns the filesystem's error (EIO, or
  EROFS once ext4's journal has aborted), nothing is recorded as having
  succeeded, and after the device recovers the same operations work
  (`//test/qemu:fault_recover_test`, `test/qemu/README.md`, "Fault
  injection"). This differs from the backing filesystem: once that has failed,
  btrfs lists nothing, while dcfs still lists the directories it has cached
  in full and still gives the file details it has cached. On xfs and
  btrfs an inode the device cannot read makes the backing filesystem answer
  "stale handle"; dcfs then looks the name up in its directory and replies EIO
  while the name is still there, keeping what it cached. One
  limit: a write through passthrough whose write-back later fails loses its
  pages in the backing filesystem, which then reports its old size once it
  re-reads the inode, while dcfs keeps serving the size it read earlier. Once
  dcfs knows of the failure, the file stays in the dirty set until the machine
  starts again: the kernel tells of it once, so no later sync could show that
  the size is on the disk. The writer is told by its `fsync` (EIO); a writer
  that never calls it is not told by anything, as on any filesystem. Each open
  is told once, as natively, also of what only dcfs's own sync was told ("Who
  is told of a failed write", below). On btrfs the kernel itself warns when it
  cannot read a cold inode (a kernel bug, which
  `//test/qemu:kernel_bug_btrfs_failed_inode_read_test` shows and
  `//test/qemu:fault_recover_btrfs_unpinned_test` tolerates).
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
- **A new cache may trust a write that failed before it.** After a write failed,
  the kernel goes on showing what it wrote until the filesystem is mounted anew.
  A cache that is deleted and made again in that time records what the kernel
  shows. After the reboot it goes on showing it, a file's size for one, until
  something changes the file, though the disk has it not. ext4 is asked when the
  cache is made, and tells of most failures: that cache is read again after the
  reboot. It does not tell of file data that it could find no blocks for ("Data
  will be lost" in the kernel's log), of a flush of the disk's cache that
  failed, and, over a source mounted read-only, of a journal that aborted while
  nobody used it; and where it gives no answer (no free inode, an immutable root
  directory, no `/sys` for dcfs to read) dcfs logs a WARNING. xfs and btrfs are
  asked of each file when dcfs first sees it, and a file whose size on the disk
  is another one is read again after the reboot; a cache that dcfs 0.4 or an
  older one made has not asked. A filesystem that dcfs has no choices for is not
  asked. If the kernel's log names such a failure, delete the cache after the
  next reboot, not before it.
- **On a filesystem dcfs has no choices for, and ext4 without a journal, the
  dirty set can grow until a reboot.** There a directory's failure to be written
  is told once too, so after a crash of the daemon alone every directory in the
  dirty set stays in it, with what changes below it, until the machine starts
  again: nothing is served wrongly, and the start after a power loss reads more.
  Each new symlink, FIFO, socket and device node stays in it too: it has no
  `fsync`, and its directory's keeps its name alone.
  A program's own sync (`DCFS_IOC_SYNC`) takes nothing out of the dirty set
  there.
- **A full disk fails requests.** With the backing filesystem full, a change
  that needs space fails with `ENOSPC`, as on the backing filesystem itself, and
  nothing about it is cached (on btrfs, which keeps metadata space apart, only
  writes of data may fail). With the cache database's disk full, a change fails
  with `ENOSPC`, and so does opening a file for writing, the first listing of a
  directory, or a look-up of a name that is there and that the cache does not
  know: in a directory that was never listed, or one that an interrupted change
  left to be looked up again (dcfs has to record what it finds). What is cached
  already is still served, and what dcfs has to read again of an object it knows
  (attributes, extended attributes, a symlink's target) is read from the backing
  filesystem at each request. A file is opened for reading all the same; if dcfs
  ends before it can record that, its next start reads the attributes of every
  file again when they are asked for (not with SOURCE mounted `noatime`, where a
  read changes none; on NFS the server decides, so there it does). A create that
  reached the backing filesystem but could not be recorded fails with `EEXIST`:
  the file exists, and the kernel then asks dcfs about the name again instead of
  remembering it as absent. A program that creates names until one is new
  (`mkstemp`, `mkdtemp`) takes `EEXIST` as "try another name", so while the
  cache cannot record anything but its first write still succeeds, each retry
  can leave a new empty file or directory behind on the backing filesystem (in
  practice the next create's first, durable write fails with `ENOSPC` first and
  ends the loop). Free space and everything works again; the entries changed
  meanwhile are re-read after the next restart.
- **On a full btrfs a failed write may leave a newer time.** After a write
  to a file, or a copy into it, fails for lack of space, dcfs can show a
  newer modification and change time for the file than btrfs kept, until
  dcfs next syncs or is restarted cleanly. The file's size and contents are
  not affected.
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

## Permissions, quotas and special bits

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
- **Setuid and setgid bits on writes follow the backing filesystem, with
  some gaps.** A write, fallocate, copy_file_range, truncate or chown
  through dcfs clears setuid and setgid as the backing filesystem would
  for the caller, by its `CAP_FSETID` as the kernel sees it: on a write,
  fallocate, copy_file_range or truncate, root without it loses the bits,
  and a non-root process that holds it keeps them. A chown clears setuid
  from anyone, and setgid where the file is group-executable; it keeps
  setgid on another file exactly where the caller holds `CAP_FSETID` or
  is in the file's group. The gaps:
  dcfs tells a `chown(path, -1, -1)` of a file that is open for writing from
  a write by the caller's system call, which it reads in
  `/proc/TID/syscall`. It cannot read that of a caller outside its pid
  namespace, or where a security module forbids it (Yama's `ptrace_scope` 3).
  Such a caller's `chown(path, -1, -1)` of a setuid or setgid file that is
  open for writing is taken for a write: by someone who does not own the file
  it succeeds and clears the bits, where the backing filesystem refuses it
  with `EPERM`; by a holder of `CAP_FSETID`, root included, it clears setgid
  from a file without group execute, where the backing filesystem keeps it;
  and if the file has file capabilities (`security.capability`), root's keeps
  the setuid or setgid bit where the backing filesystem clears it: this one is
  the unsafe direction, and it stays until the kernel says which it is (FUSE
  forwarding the kill bits). Without a writable open, such a caller's
  `chown(path, -1, -1)` of a setuid or setgid file with file capabilities that
  it may not chown removes the capabilities and then fails with `EPERM`; the
  backing filesystem fails it before it touches them.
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
- **One thing goes wrong where dcfs cannot know a caller's supplementary
  groups.** That is a client of an NFS export of dcfs, and, where dcfs runs in a
  container of its own, a process on the machine or in another container
  (running dcfs's container in the machine's pid namespace, `--pid=host`, avoids
  that one). A setgid file that its group may not run, and whose group is one of
  those, or becomes it by root's chown, loses its setgid bit at a truncate, a
  chown, a chgrp or a set of its ACL by that caller. Natively it keeps it. The
  bit does nothing on such a file. The kernel does not tell dcfs whether the
  caller is in the group, and to keep the bit for one who is not would be worse.
- **A root caller without `CAP_SYS_ADMIN` sees `trusted.*` names.** ext4
  and xfs list `trusted.*` xattr names only to a holder of `CAP_SYS_ADMIN`;
  through dcfs a caller of another uid is listed as natively (dcfs leaves
  them out of its cached list for it, or on a filesystem type it does not
  know asks the backing as the caller:
  `TrustedXattrNamesAreListedAsNatively`), but uid 0 without the
  capability, as in a container that drops it, is listed them all: dcfs
  does not read root's capabilities. Their values stay out of its reach
  (the kernel refuses the `getxattr` itself).
- **With dcfs chrooted in a directory closed to others, the ACL of a FIFO, a
  socket or a device cannot be set or removed by its owner.** Unless the
  owner may search the daemon's root directory, the `setxattr` or
  `removexattr` gets `EACCES`: Linux 6.12 has no such call by an `O_PATH`
  descriptor, so dcfs makes it as the caller by `/proc/self/fd`, a path that
  begins at that root.
- **A POSIX ACL longer than a page (over 511 entries, with 4 KiB pages) is
  `E2BIG`.** The kernel's FUSE client asks for an ACL with one page of room,
  so every check of permissions that needs a longer one fails, root's too,
  and none can be set through dcfs. xfs and btrfs can hold such an ACL, made
  on the backing filesystem itself; ext4 cannot, unless it was made with
  `ea_inode` (`test/qemu/guest/caller_capabilities_test.cc`:
  `AnAclLongerThanAPageIsE2bigOnlyThroughDcfs`).
- **On a source mounted without ACLs, setting an ACL fails with another
  error.** Of ext4, xfs and btrfs only btrfs has such a mount (`noacl`).
  Natively each change of an ACL is `EOPNOTSUPP` there. The kernel takes every
  FUSE mount for one with ACLs, so it first checks the object and the caller,
  and answers by itself: `EPERM` to one who is not the owner, `EACCES` for a
  default ACL on a file, and success for the removal of one, which changes
  nothing. Any other change of an ACL gets the `EOPNOTSUPP`
  (`test/qemu/guest/xattr_errors_test.cc`). The fix is entry 17 of the
  [kernel patches list](plan/notes/kernel-patches.md).
- **Whether the source has ACLs is asked once, at the start.** A remount of a
  btrfs can turn them on or off while dcfs runs: one that does not repeat
  `noacl` turns them on (by reading, Linux 6.18: `btrfs_init_fs_context` and
  `btrfs_reconfigure` in `fs/btrfs/super.c`). dcfs does not see it. Where they
  were off it goes on answering `EOPNOTSUPP` for them, and the kernel checks
  permissions by the mode alone, so an entry of an ACL that denies access is
  not obeyed. Restart dcfs after such a remount.
- **A program refused by fanotify or by a security module on the backing
  sees `EIO`.** The kernel opens the backing file itself for each open of a
  file through dcfs, and answers any failure of that with `EIO`, not with
  the refusal's own error (`EPERM`, `EACCES`).

## NFS clients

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
  fully needs a kernel change (docs/design.md, "mmap after close").
- **Over a filesystem other than ext4, xfs and btrfs, NFS handles do not survive
  deleting the cache database.** They fail with `ESTALE`, never by resolving to
  a different file. Handles do survive restarts of dcfs, and crashes, but a
  power loss can lose those of rows recorded since the database's last durable
  commit (see "Shutdown, crashes and restarts"; the same `ESTALE`). An NFS
  server's handle does not fit into the 96 bits that FUSE has for one, and tmpfs
  does not tell its generations.
- **A handle can reach a file outside a source that is not a whole filesystem.**
  Over ext4, xfs and btrfs a handle is an inode number and a generation, and a
  file does not tell whether it is below the source. A client that guesses both
  reads or writes the file with the permissions it has there; a directory
  outside is refused. dcfs caches nothing of a file that only a handle led to,
  until a name below the source leads to it.

## Access times and spin-ups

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
  wiped (the backing filesystem's older one comes back). So under relatime and
  strictatime the kernel asks dcfs for a symlink's target at each `readlink`
  and at each walk through it, one request each time, which dcfs answers from
  its cache. Under `noatime` the kernel keeps the target. dcfs stamps none where
  the backing filesystem takes none: read-only, `nodiratime`, an owner that
  an idmapped mount does not map, and a directory with `chattr +A`. That last
  flag dcfs knows of a directory that it has listed on the backing filesystem,
  or whose flags were set through dcfs, only while the kernel keeps the
  directory's inode. After that, or a restart of dcfs, one listed from the cache
  alone is stamped all the same. So is one made through dcfs in a directory
  with the flag, which it inherits on ext4 and xfs, until it is listed on the
  backing filesystem; and a symlink that inherited it always. Neither is
  mended yet. After a power loss while a
  file was open, the next start leaves its attributes unknown and reads
  nothing; the first stat then shows what the backing filesystem kept,
  which may be the access time from before the last reads (the backing
  filesystem had not written theirs back). A power loss soon after a file was
  opened or read can also do the opposite: the backing filesystem kept the new
  access time, and dcfs shows the one from before the read until the file is
  next opened and closed. The cache's disk had not yet stored that the file was
  opened. `st_blocks` can lag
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
  [`formal/README.md`](../formal/README.md),
  "Spin-ups").
- **What nobody has read yet can wake the disk later.** dcfs reads what a
  request asks for and nothing more. A lookup (a `stat`, an open) in a
  directory that no program has listed reads that one name. Another new name
  there, or the first `ls`, reads the disk again, and wakes it if it went to
  sleep in between. So does the first `ls -l` after an `ls`, which asked for the
  names alone. List a tree once with `ls -lR` to have all its names and their
  attributes in the cache (`formal/limitations/spinup_lookup_apart.cfg`,
  `spinup_plain_listing_apart.cfg`).
- **The spin-ups of `dcfs stats` are an estimate.** Without dcfs some of the
  requests that it counts would have needed no disk, or needed one that it does
  not count:
  - The kernel might have kept what it asked dcfs for again after it had
    dropped it, as it keeps the source's own metadata: the spin-ups without dcfs
    are then too many.
  - A listing that the kernel answers from its memory may write an access time
    without dcfs (`relatime`), and the listing of a directory that the kernel
    never lets go, such as the root, counts once: they are then too few.
  - I/O of the disks in a long quiet, at a time that dcfs does not know, leaves
    that time out. This is so for each use of the disks past dcfs, and for what
    the kernel writes back when no request follows.
  - With `mountpoints=` the kernel asks again for a name below a mountpoint that
    is not there, which without dcfs it would remember: they are then too many.
  - The disks are found when dcfs starts. One that is added to the filesystem
    later, or takes another's place, is not seen until dcfs starts again.
  - A step of the system's clock counts as time that passed.
  - A journal or a log on a disk of its own is not among the disks.
  - The disks count as one, although each may sleep alone.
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

## Differences a program can see

- **A create of a file that something made behind dcfs can say `EEXIST`.** A
  program that dcfs cannot see in `/proc` gets it once, though it did not ask
  for `O_EXCL`, of a FIFO, a device or a symlink, and with `O_TRUNC` of
  another user's file in a directory with the sticky bit.
- **O_DIRECT is direct, with gaps.** With passthrough the kernel opens its
  backing file with the caller's flags, so O_DIRECT is direct as natively, but
  an `F_SETFL` that turns it on or off later does not reach that backing file
  (tracked in the plan: 17.6). "As natively" includes the backing's own
  fallbacks: on btrfs before 7.3 an O_DIRECT write to a file with data
  checksums is done as a buffered one
  (`fs/btrfs/direct-io.c:btrfs_direct_write`; v6.15, commit 968f19c5b1b7,
  backported to 6.12.122), whose ordered extent completes after the call
  returns, and an O_DIRECT read in that gap fails with `-ENOTBLK` in
  `lock_extent_direct` and is served through the page cache, natively as
  through dcfs. A write's fdatasync closes the gap; 7.3 writes direct again
  (e9b7b9d9e78e). Measured natively at 6.12.122: 3139 of 5000 unsynced writes
  were followed by a cached read, none of 5000 synced
  (`kernel_facts_passthrough_test.cc:DirectPagesAfterWriteAndRead`). Without
  passthrough dcfs reads and writes through a descriptor opened with the
  caller's O_DIRECT, and follows `F_SETFL`, so the backing's alignment rules
  apply to the offset and the length, but not to the caller's buffer address,
  which the kernel does not pass to dcfs (it pins the caller's pages and copies
  them to or from dcfs's own buffer: `fs/fuse/file.c:fuse_get_user_pages`,
  `fs/fuse/dev.c:fuse_copy_args`, Linux v7.3-rc7). Natively on ext4 and xfs, a
  buffer whose address is not a multiple of the device's DMA alignment (its
  queue's `dma_alignment` plus one: 512 bytes unless the driver asks for more,
  `block/blk-settings.c:blk_validate_limits`) is EINVAL
  (`fs/iomap/direct-io.c:iomap_dio_bio_iter_one` through
  `block/bio.c:bio_iov_iter_get_pages`; pinned by
  `test/qemu/guest/kernel_facts_passthrough_test.cc:ODirectPassthroughTest.BehavesLikeTheBacking`);
  through dcfs it is served, through the bounce buffer of
  `dcfs/backing.cc:ReadFile` and `WriteFile`. Also without passthrough, dcfs
  reopens the file with O_DIRECT at the first READ or WRITE that carries it,
  not at the open, so a reopen the backing refuses fails that I/O. On a backing
  without direct I/O, the open and the `F_SETFL` succeed where natively they
  are EINVAL (`fs/open.c:do_dentry_open`, `fs/fcntl.c:setfl`), and each such
  READ and WRITE then fails with EINVAL. On a file made immutable or append-only
  since a writable open, such a READ is EPERM where the native descriptor reads
  on, and an append-only file's WRITE too
  (`dcfs/dir_cache_fs_open_test.cc:DirCacheFSTest.ADirectReadOrWriteWhoseReopenTheBackingRefusesFails`).
- **A file made immutable while a program has it open for writing takes less
  from that program, on xfs and btrfs.** There an open descriptor keeps its
  rights after `chattr +i` (ext4 refuses all of this itself). Through dcfs two
  things fail with `EPERM` that work natively. An `ftruncate` fails with
  passthrough: dcfs has to open the file anew for it, which an immutable file
  refuses. It could hold a write descriptor from the open on, but then a program
  just written could not be started from the source's own path for a moment
  ("Text file busy", above), which is worse. (Without passthrough dcfs holds one
  anyway, and the `ftruncate` works.) And a write fails, with passthrough or
  without, if it has to take away the file's setuid or setgid bit or its
  capability: the kernel leaves that to dcfs, which has no call for it that an
  immutable file allows. The write that Linux itself would take them away with
  cannot stand in for it, as it would change data, and an `ftruncate` to the
  file's own size could cut off what another program appends meanwhile. Nothing
  is written then, and the bits and the capability stay. Every other write goes
  through (`test/qemu/guest/per_open_flags_test.cc`:
  `AnImmutableFilesOldWriterPassthrough`, `AnImmutableFilesOldWriterDeclined`).
- **A writer with `CAP_SETFCAP`, as root has, cannot write to an append-only
  file (`chattr +a`) that has a file capability.** The write gets `EPERM`.
  Natively it takes the capability away. The kernel asks dcfs for that with the
  request of a `removexattr(2)`, which such a file refuses, and dcfs cannot tell
  one from the other of a caller who may make both. Any other writer's goes
  through (`test/qemu/guest/per_open_flags_test.cc`:
  `AnAppendOnlyFileLosesItsPrivilege`). Where the filesystem has no
  `fallocate(2)` for the file, as ext4 has none for one without extents, a
  write to an append-only file that is setuid, setgid or has a capability gets
  `EOPNOTSUPP`.
- **A failed or no-op `fallocate(2)` can strip file privileges.** For an
  unprivileged writer, a hole punch on an append-only file fails with `EPERM`
  on ext4, xfs and btrfs either way, but through dcfs it can remove the
  file capability before returning. Punching an existing hole on btrfs can
  remove the setuid and setgid bits even though the punch succeeds and changes
  no data. On an NFSv4.2 backing, `FALLOC_FL_KEEP_SIZE` returns `EOPNOTSUPP`
  either way, but through dcfs it can remove the setuid and setgid bits. FUSE
  calls `file_modified` before sending the allocation request
  (`fs/fuse/file.c:fuse_file_fallocate`, Linux v6.12.122, v6.18.68 and v7.3.9).
  The backing performs the append-only check, hole check or mode check
  before removing privileges (F4240).
- **Some `fallocate(2)` modes always return `EOPNOTSUPP`.** FUSE rejects
  `COLLAPSE_RANGE`, `INSERT_RANGE`, `UNSHARE_RANGE` and `WRITE_ZEROES`
  before asking dcfs
  (`fs/fuse/file.c:fuse_file_fallocate`, Linux v6.12.122, v6.18.68 and v7.3.9).
  Natively ext4 and xfs can collapse or insert a range, xfs can unshare one,
  and ext4 and xfs can support `WRITE_ZEROES`, depending on the kernel and
  storage device (F4242).
- **A client of an NFS export of dcfs cannot set one time alone to now on an
  append-only file (`chattr +a`).** It gets `EPERM`. Natively the client can, if
  it owns the file or may write to it: nfsd asks the filesystem for that
  without the check that a `utimensat(2)` of one time has
  (`fs/utimes.c:vfs_utimes`, `fs/attr.c:may_setattr`, Linux v6.18), and dcfs has
  no other call for it. Both times to now work.
- **`truncate(2)` to 0 of a file that is empty already and that a program has
  open sets its times, on xfs and btrfs.** Natively they leave the mtime and the
  ctime where a `truncate(2)` changes no size, and an `open(2)` with `O_TRUNC`
  sets them. The kernel sends dcfs the same request for both
  (`fs/fuse/dir.c:fuse_do_setattr`, Linux v6.18), and dcfs takes it for the
  open's. Any other `truncate(2)` leaves the times as natively
  (`test/qemu/guest/per_open_flags_test.cc:ATruncateOfAnEmptyOpenFileMovesTheTimes`).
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
- **A listing's order is not the backing's.** A directory that dcfs lists for
  the first time comes in parts, each of about 64 KB of names, in the order of
  its files' inode numbers, and in the same from the cache, which has their
  attributes in that order. Names that dcfs met before that listing come first,
  and names created after it last, as POSIX allows; boundary stubs come after
  the rest. A directory in a cache that an older dcfs made keeps the order it
  had until dcfs reads it again, and its first listing after a start may be
  slow.
- **Reflinks fail with `EOPNOTSUPP`; most ioctls with `ENOTTY`.** The kernel
  answers `FICLONE`, `FICLONERANGE` and `FIDEDUPERANGE` itself and FUSE has no
  way to forward them (`fs/ioctl.c:do_vfs_ioctl`;
  `fs/fuse/file.c:fuse_file_operations` has `.copy_file_range` and no
  `.remap_file_range`; Linux v7.3-rc7), so `cp --reflink=always` fails on every
  backing filesystem. `copy_file_range` does reach the backing filesystem, which
  on btrfs and xfs shares the extents as a reflink would: `cp --reflink=auto`
  (coreutils' default) gets that. Of the other ioctls only
  `FS_IOC_GETFLAGS`/`FS_IOC_SETFLAGS` and
  `FS_IOC_FSGETXATTR`/`FS_IOC_FSSETXATTR` (`chattr`, `lsattr`),
  `FS_IOC_GETVERSION`, `FITRIM` (`fstrim`) and `FS_IOC_GETFSLABEL`/
  `FS_IOC_SETFSLABEL` (`xfs_io -c label`, `btrfs filesystem label` on the mount)
  reach the backing filesystem (but `chattr +F`, which would make a directory
  case-insensitive, fails with `EOPNOTSUPP`); any other fails with `ENOTTY`. A
  set, a trim and a label go to the backing as the caller, with the caller's
  capabilities, so the backing filesystem's own checks answer as natively
  (`chattr +j` on ext4 needs `CAP_SYS_RESOURCE`, `fstrim` and a label set
  `CAP_SYS_ADMIN`; a read-only backing refuses a label set with `EROFS`, but a
  dcfs mount started or remounted `ro`, or bound read-only, does not).
  `FS_IOC_SETVERSION`, which dcfs does not forward, fails with `EFAULT` and not
  `ENOTTY` if the caller has an int at the end of its memory: the command's
  number says a long, all of which the kernel reads before it asks dcfs
  (`fs/fuse/ioctl.c:fuse_do_ioctl`, Linux v6.18), where ext4 reads an int
  (`fs/ext4/ioctl.c:__ext4_ioctl`). The kernel keeps its cached attributes of a
  FUSE file after a successful `FS_IOC_SETFLAGS` or `FS_IOC_FSSETXATTR`, so dcfs
  drops them before it replies: a `stat` right after `chattr` shows the new
  ctime, and after an xfs `FS_IOC_FSSETXATTR` the setuid and setgid bits it
  cleared, as natively. `O_TMPFILE`, and linking such a file into a name, work.
- **`FIOQSIZE` can report an old allocated byte count.** After allocation
  it can still report zero. After a `stat` updates the count and a hole punch
  frees the blocks, it can still report the allocated count. Native xfs
  answers zero in both cases, even when `stat` reports blocks. The VFS reads
  the inode's count without asking FUSE to refresh it
  (`fs/ioctl.c:do_vfs_ioctl`, Linux v6.12.122, v6.18.68 and v7.3.9; F4241).
- **`filefrag` finds no extents in a regular file.** FUSE has no request for
  `FS_IOC_FIEMAP`, which fails with `EOPNOTSUPP` (`fs/ioctl.c:ioctl_fiemap`),
  and the kernel answers `FIBMAP` with block 0 where the mount is not on a block
  device (`fs/fuse/file.c:fuse_bmap`, Linux v6.18 and v7.4). So root is told
  that a file with data has 0 extents. Ask for the file on SOURCE instead, which
  is only read.
- **A file lock holds within the mount only.** The kernel keeps the locks of
  `fcntl(2)` and `flock(2)` itself, between all programs that use the mount and
  the NFS clients of its export. dcfs hears of none and takes none on the
  backing file, so a program that locks the file on SOURCE directly, or on
  another machine if SOURCE is on NFS, is not kept out. Nothing but dcfs may
  change SOURCE anyway. If dcfs asked for the locks, the kernel would refuse
  each one of an NFSv3 client with `ENOLCK` (`fs/fuse/file.c:fuse_setlk`, Linux
  v6.18 and v7.4).
- **`epoll_ctl(2)` accepts a regular file of the mount.** ext4, xfs, btrfs and
  NFS refuse one with `EPERM`, as their files have no `poll` operation. Every
  regular file on FUSE has one (`fs/fuse/file.c:fuse_file_operations`, Linux
  v6.18 and v7.4), and `epoll_ctl` asks only for that
  (`fs/eventpoll.c:do_epoll_ctl`), so no answer of dcfs changes it. Such a file
  is always ready, as it is to `poll(2)` and `select(2)` on any filesystem. A
  directory is refused as natively.
- **`statx(2)` does not report the `chattr` attributes.** `chattr +a +i +d`
  reaches the backing file, but the
  attributes (`STATX_ATTR_APPEND`, `_IMMUTABLE`, `_NODUMP`, `_COMPRESSED`) are
  not in `statx(2)`'s answer through dcfs: FUSE has no way to carry them
  (generic/424). A
  second dcfs over a source another dcfs already serves needs its own cache
  database, and then sees the other's changes as out-of-band (xfstests mounts
  its scratch device several times at once in generic/411, 589 and 732).
- **An unappended write at the end of an append-only file succeeds where the
  kernel refuses it, when dcfs serves the write itself.** A file that is
  `chattr +a` takes only appends, and a `pwritev2(RWF_NOAPPEND)` (which musl's
  `pwrite` is) answers `EPERM` at any offset. Through passthrough the write
  goes straight to the backing file and answers so (pinned by
  `test/qemu/guest/kernel_facts_passthrough_test.cc:NoAppendPassthroughTest`).
  Where dcfs serves it, a write off the end of the file gets that `EPERM` and
  changes nothing, but one at the end reaches dcfs as an append does and
  appends: the kernel's request does not say which it was.
- **Removed objects that are still referenced behave as on the backing
  filesystem.** A process whose working directory was removed, or an `O_PATH`
  descriptor on an unlinked file, sees and can change what a local filesystem
  allows (`stat` reports `nlink` 0, `chmod`, `truncate` and xattrs work, an
  unlinked file can be reopened through `/proc/<pid>/fd/<n>`), and linking one
  back gets the local filesystem's answer: `ENOENT` for a file with no link left
  (Linux links such a file only if `O_TMPFILE` made it, `fs/namei.c:vfs_link`,
  Linux v7.3-rc7, which works through dcfs), `EPERM` for a directory.
- **File names are bytes, but only the logs show them escaped.** dcfs
  treats names, symlink targets and xattr names as unmodified bytes (any
  byte but NUL, and `/` in a name; no normalization, no case folding, no
  text decoding), and whatever the backing filesystem accepts or rejects
  (255-byte names, 4095-byte symlink targets, 1023 on xfs) it accepts or
  rejects the same way. Wherever dcfs prints one in a log line or error
  message it escapes it (`\n`, `\xff`; see `bedrock/escape.h`), so a name
  with a newline cannot forge a log line. dcfs writes no
  `/etc/fstab` or `exports(5)` text, so a space or another special character
  in a path there is yours to escape in octal (`\040`). The paths given on the
  command line (SOURCE, the
  mount point, `cache_db`) are not escaped in startup messages yet.
- **Generation 0 objects.** dcfs reads the backing inode generation
  (`FS_IOC_GETVERSION`) only for regular files and directories; symlinks,
  device nodes, FIFOs and sockets, and every object on a filesystem without
  generations, have generation 0. For them, detecting a recycled inode
  number relies on the stored file handle and the birth time. ext4, xfs
  and btrfs encode the generation in their handles, so this is covered
  there; on a filesystem whose handles carry no generation and which
  reports no birth time, a stale row could match a new object.

## Bugs of the kernel

- **A Linux bug can oops the kernel when casefold is enabled online.**
  `EXT4_IOC_SET_TUNE_SB_PARAM` turns the casefold feature on under a
  mounted ext4 without loading the filesystem's encoding, so the next
  `readdir` of a `chattr +F` directory dereferences NULL (Linux 6.18 to
  7.3-rc). It needs no dcfs; the guest test
  `casefold_tune_oops_test` reproduces it, and skips while the kernel has it.
