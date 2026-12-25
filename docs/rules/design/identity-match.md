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
can go while another was never listed. So the row is kept, and the reply is the
backing's own `ESTALE`: with no name, only a handle or a descriptor leads to it,
and natively that says `ESTALE` too, whether the object is gone or cannot be
read. If the way up ends at a directory with no name, it is `EIO`.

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
  `ESTALE`. If one has that mark, the start looks every unknown name up and
  lists the directories whose listing it lost, as a readdir would
  (`ForgetGoneRows`). Finding a name of the object takes the mark; a noted row
  that still has it goes.
  A power loss may also give a removed directory back, with the object in it
  and no row of it in the cache. So a directory that such a start first finds,
  or that is found while a row is kept, is listed too (`EnsureDirectory`).
  One read that fails keeps all of them, for the next start that recovers,
  dirty or not, which probes them again; so one bad directory keeps them for as
  long as it is bad. So do more than 10,000 names to list, over all levels, a
  directory counted as ten (some 1,000 reads of a cold disk; `kNamesToList`):
  nobody is served meanwhile, and a gone row costs its space alone. But what a
  start listed is listed, so the next one gets further, and a client's own
  listing helps too. A start whose database refuses to record what is kept
  fails: a sync point of its run would clear the dirty rows, and no later start
  would know.
- **A tree known whole decides the rest.** If every named directory's listing
  is complete, a row that no name holds is a gone object's, whatever its link
  count (`ForgetNamelessRows`, at a start after an unclean stop or one that
  recovered a row). It reads the cache alone, and leaves a file that a dead
  mount may still have open. A directory of `dcfs.mountpoints` is never listed
  and may hold a file's other link, so with one this rule decides nothing.

A directory of `dcfs.mountpoints` holds what dcfs is not to list, often another
directory, so it could keep every row for ever. The first start with a new name
therefore closes it (`NoteMountpointsInCache`): it takes the mark from every
row, as an object's lost name may be in there, forgets what is cached below it,
and syncs the backing once (`MakeDurable`: a `syncfs`, as a fresh cache's start
does, whatever the dirty set says; on a filesystem dcfs has no choices for, not
while the fsync of a directory has failed, of which a later `syncfs` says
nothing). From then on nothing changes there through dcfs, so no start asks it
for a name the cache lost. A power loss can still bring something back into it
where the `syncfs` was wrong (an ext4 whose journal stopped while idle, or an
error that an earlier `syncfs` was told). That has its only name below the
mountpoint, and the rows of such dcfs forgets by design: an NFS handle of it
says `ESTALE`.

A row stays that has no such mark (a power loss took back the records of its
removals, its other link was never listed, or no start had decided it when a
directory of `dcfs.mountpoints` was closed), while some directory is not listed
or there is a directory of `dcfs.mountpoints`.

The checks cost a few opens and a `name_to_handle_at` per name, on an error
path only, with no interruption point before them: `OpenNode` also runs
inside some mutations' phase 3 (Setattr's attribute refresh), where an
interruption must not happen.
