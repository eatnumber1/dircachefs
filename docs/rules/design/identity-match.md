---
id: rule-identity-match
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: identity-match
order: 10
layout: block
title: Matching a row to a backing object
index: protocol
index_order: 100
index_with: identity-model
---

Before dcfs treats an object as the object of a row, dcfs must compare the
inode number, the file handle, the known generation and the known birth time.
dcfs must keep the row of an object until a proof of the deletion of the
object. `ESTALE` is not a proof of the deletion.

<!-- background -->

A row describes the same backing object only if all of these hold
(`UpsertInode` when recording, `VerifyBackingIdentity` in
`backing.cc` when reopening):

- the inode numbers match (both are on the filesystem the start checked);
- the generations match, when both are known (nonzero);
- the stored handle bytes match;
- the birth times match, when both are known ("known" is a birth time the
  backing reported with `STATX_BTIME`, the epoch 0 included; one it did
  not report is unknown, and unknown on either side agrees).

The generation is only read for regular files and directories, and is 0 on
filesystems without `FS_IOC_GETVERSION` (an ioctl needs a real file
descriptor, and reopening a FIFO or device for one could block or have side
effects). On ext4, xfs and btrfs it is read from the handle (`GenerationOf`
in `backing.h`): the handle holds it and opens no object of another, and
another open of the object would have ext4 write its superblock. So
comparing the handle bytes covers symlinks and special files there.
The birth time covers btrfs, which can reissue a byte-identical handle
(same inode number and generation) after its own power loss. All three are
already in hand when a row is written or verified, so this costs no
syscall.

When the backing filesystem recycles an inode number, the old row no
longer matches. dcfs invalidates it (deletes it; see the trigger in
[the schema](#the-schema)) and creates a new row with another generation,
and with another id where ids are counted up. A handle for the old row then
gets `ESTALE`: from the kernel, which compares the generation of the
`LOOKUP(nodeid, ".")` reply, or from dcfs, where the id has no row or is held
for the old object.

**`ESTALE` from `open_by_handle_at` is not proof of absence** (step
11.3b). xfs and btrfs also return it for an inode the device cannot read,
and dcfs used to forget the row and reply `ENOENT` for a name that
exists: an unknown answered as negative. Now `OpenNode`, after an `ESTALE`
of the open or of the identity check, asks the directory that the object's
present name is in (`PresentName`, `FileHandle::FromDirEntry`). If the
name is gone (`ENOENT` from a readable directory) or holds another handle,
the object is gone, the row is forgotten and the reply is `ESTALE`. If it
holds the same handle, or cannot be read, the reply is `EIO` and the row
stays, its attributes unknown. If the directory answers `ESTALE` itself, its
own name is asked for in the next directory up, and so on: the way up asks
each directory once, in a loop, so it ends whatever the cache holds. The
highest one's answer is every one's below it.

An object with no present name in the cache cannot be asked about, and that
is no evidence either: a crash's recovery drops the names of a directory that
the crashed run changed, live objects' too, and the one cached link of a file
can go while another was never listed. So the row is kept, and the reply is the
backing's own `ESTALE`: with no name, only a handle or a descriptor leads to it,
and natively that says `ESTALE` too, whether the object is gone or cannot be
read. If the way up ends at a directory with no name, it is `EIO`.

If the object is there, a listing or a lookup of its name finds the row again
by its handle and names it. If it is gone, the row costs its space and no
more. It goes when the inode number comes back with another object, or by one
of two rules (row F3078):

- **A removal records what it knows.** `inodes.nlink` is never below the
  object's link count while a name of it is known: a `LINK` raises it in its
  phase 1. So a removal that cannot read the object (`ESTALE`, `EMFILE`)
  takes one off it, and at 0 the row goes. A delete that the database refuses
  is tried again at the next removal and at the stop. No part of this can go
  (`formal/gone_rows.tla`). Without the count of a `LINK` before it happens,
  an `O_TMPFILE` file that a crash cuts off after its first link still says 0
  links, and `ForgetUnnamedRows` deletes a live file's row with its dirty
  mark. Without the count off, the row stays for good where one commit syncs
  everything (ext4 with a journal, btrfs), as that clears a mark and asks no
  handle; and an NFS backing says `ESTALE` of every removed file.
- **A start that recovers opens each dirty row by its handle**
  (`ProbeRecoveredRows`). A removal marks its object dirty before its syscall,
  so the row of one that a crash or a power loss cut short is among them. The
  row goes if the object has no link left, or if its number has another object.
  It stays if the handle answers `ESTALE` or fails otherwise: that is no proof
  (above). The backing's handle of a live object works again once the disk can
  read it, and so must ours: NFS clients keep their handles (russ, 2026-12-25,
  asked "Should dcfs keep the README's promise that NFS clients' file handles
  stay valid?": "Yes, that's a firm requirement.").

A gone object's row that both rules miss stays, and no start decides it later:
the removal failed to record itself (the database refused), or a crash or a
power loss cut it short. The daemon killed leaves one at most, the removal in
flight; a power loss, those since the last durable commit of the database whose
object had a durable mark already. Each costs some 150 bytes of the cache, and
nobody is served from it: nothing but a handle leads to it, and that answers
`ESTALE` (`test/qemu/guest/cut_removal_test.cc`). Its mark goes with the next
commit where one commit syncs everything; where each object is synced it stays,
and each sync point that runs opens the handle again.

**Where a row is deleted.** A dirty mark protects a row only while the row is
there: the object's next row is a clean one. So each place that deletes one has
to know that the object is gone, or that the disk has its changes:

- **Gone, for its inode number or its handle has another object**:
  `VerifyBackingIdentity`, `UpsertInode`, `UpsertRoot`.
- **Gone, for its handle answers `ESTALE`, and its cached name is absent or
  another object's, or a directory above it is gone**: `ForgetIfGone`.
- **Gone, for its link count was read as 0**: a removal's phase 3, the last
  close, the last `FORGET` of a written file, a start's probe
  (`ProbeRecoveredRow`), the undo of an `O_TMPFILE`. And a removed directory.
  Each again where the database refused the delete (`RetryRefusedDeletes`).
- **Gone, for its row's count says so**: a removal that cannot read the object,
  as above. It has found the object's name, and with it its count.
- **Gone, for it had no link and no name when the last run recorded it**:
  `ForgetUnnamedRows`, at a start on the same boot and mount. On another a
  power loss may have undone the removal of a file that was open. There the
  recorded 0 becomes unknown (`DoubtUnlinkedRows`), and the row is one like any
  other: the start asks its handle if it is dirty.
- **The whole cache, whatever is gone**: a start that replaces it, and a
  database that somebody deleted. A fresh one syncs the backing before it
  records anything (`SyncIfOwed`).

None is deleted for being below a name of `mountpoints`: it keeps its
handle and its mark, and what can change about it is unknown (`ForgetSides`).

The checks cost a few opens and a `name_to_handle_at` per name, on an error
path only, with no interruption point before them: `OpenNode` also runs
inside some mutations' phase 3 (Setattr's attribute refresh), where an
interruption must not happen.
