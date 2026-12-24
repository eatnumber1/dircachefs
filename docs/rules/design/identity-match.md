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
present name is in (`NamesToAskAbout`, `FileHandle::FromDirEntry`). If the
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
more. It goes when the inode number comes back with another object, or at the
probe below, which asks only about rows that are dirty: once a sync point has
cleared the row's mark, no start looks at it again. No ordinary removal
leaves such a row; one whose record failed does, and a crash whose probe
cannot tell (row F3078).

That probe, of the rows a crashed run left dirty (`ProbeRecoveredRows`), is
the one place that takes such an object for gone, since every object that the
crashed run removed looks so. It first asks the unknown names (at most 16):
one that holds the object, one that cannot be checked, or more of them, keeps
the row; so do more links than one when dcfs last knew, and a file that a
dead mount may still have open. A live object that the backing cannot read
just then loses its nodeid by it (`limitations/ident_recovered_nameless`) and
nothing else: its attributes and names were unknown already, and the row that
a listing gives it is born dirty, as its directory is dirty.

The checks cost a few opens and a `name_to_handle_at` per name, on an error
path only, with no interruption point before them: `OpenNode` also runs
inside some mutations' phase 3 (Setattr's attribute refresh), where an
interruption must not happen.
