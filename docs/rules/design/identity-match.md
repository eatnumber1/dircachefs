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

A row describes the same backing object only if all of these hold
(`UpsertInode` when recording, `VerifyBackingIdentity` in
`backing.cc` when reopening):

- the inode numbers match (both are on the filesystem the start checked);
- the generations match, when both are known (nonzero);
- the stored handle bytes match;
- the birth times match, when both are known ("known" is a birth time the
  backing reported with `STATX_BTIME`, the epoch 0 included; one it did
  not report is unknown, and unknown on either side agrees).

The generation is only read for regular files and directories (an ioctl
needs a real file descriptor, and reopening a FIFO or device for one could
block or have side effects), and is 0 on filesystems without
`FS_IOC_GETVERSION`. The handle bytes still encode the real generation on
ext4, xfs and btrfs, so comparing them covers symlinks and special files.
The birth time covers btrfs, which can reissue a byte-identical handle
(same inode number and generation) after its own power loss. All three are
already in hand when a row is written or verified, so this costs no
syscall.

When the backing filesystem recycles an inode number, the old row no
longer matches. dcfs invalidates it (deletes it; see the trigger in
[the schema](#the-schema)) and creates a new row with a new id and
generation. A handle for the old row then gets `ESTALE` from dcfs itself:
the old node id never resolves to the new row, so `OpenNode`'s
`VerifyBackingIdentity` rejects the mismatch whenever the kernel reaches
dcfs for it.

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
can go while another was never listed. So that is `EIO`, the row kept. Until
2026-12-24 it was believed to be gone.

If the object is there, a listing or a lookup of its name finds the row again
by its handle and names it. If it is gone, the row costs its space and no
more. It goes when the inode number comes back with another object, or by one
of three rules (row F3078; `formal/gone_rows.tla`):

- **A removal records what it knows.** `inodes.nlink` is never below the
  object's link count while a name of it is known: a `LINK` raises it in its
  phase 1. So a removal that cannot read the object (`ESTALE`, `EMFILE`)
  takes one off it, and at 0 the row goes. A delete that the database refuses
  is tried again at the next removal and at the stop.
- **A start that recovers asks the names.** The phase 1 of a removal of an
  object's only link says so in the row (`inodes.removing_only_link`): then
  the object has no link but at a name the cache can still ask about. The
  probe of the dirty rows (`ProbeRecoveredRows`) notes the ones that say
  `ESTALE`. If there are any, the start looks every unknown name up and reads
  the directories whose listing it lost, each once, comparing inode numbers
  and then handles (`ForgetGoneRows`). A noted row with that mark that none
  of them holds goes. One read that fails, a directory that says `ESTALE` and
  may be there, or more than 256 directories or a million names to read keep
  all of them for the next start that recovers, dirty or not; so one bad
  directory keeps them for as long as it is bad.
  A power loss may also give a removed directory back, with the object in it
  and no row of it in the cache. So a directory that such a start first finds,
  or that is found while a row is kept, is read too (`EnsureDirectory`), and
  one that is only seen in another, with no row, keeps all of them.
- **A tree known whole decides the rest.** If every named directory's listing
  is complete, a row that no name holds is a gone object's, whatever its link
  count (`ForgetNamelessRows`, at a start after an unclean stop or one that
  recovered a row). It reads the cache alone, and leaves a file that a dead
  mount may still have open. A directory of `dcfs.mountpoints` is never listed
  and may hold a file's other link: with one, only the rows of directories go
  so.

A row stays that has no such mark (a power loss took back the records of its
removals, or its other link was never listed), while some directory is not
listed or there is a directory of `dcfs.mountpoints`.

The checks cost a few opens and a `name_to_handle_at` per name, on an error
path only, with no interruption point before them: `OpenNode` also runs
inside some mutations' phase 3 (Setattr's attribute refresh), where an
interruption must not happen.
