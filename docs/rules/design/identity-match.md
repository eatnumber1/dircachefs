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
of the open or of the identity check's statx, asks the parent, through its
own descriptor, about the object's name
(`NamesToAskAbout`, `FileHandle::FromDirEntry`): if its present name
is gone (`ENOENT` from a readable parent) or names another handle, the
object is gone, the row is forgotten and the reply is `ESTALE`, as before;
if it names the same handle, or the parent cannot be opened or read, the
reply is `EIO` and the row stays, its attributes unknown. An object whose
names a failed mutation left unknown has no present name, and an unknown
dentry does not say which object it named: the unknown names (at most 16)
are asked instead, and one that names the same handle, one that cannot be
checked, or more unknown names than that, is `EIO`. With no name at all
the `ESTALE` is believed. The parent is opened with `OpenNode`, which may
ask its own parent the same way: the recursion climbs the cached
ancestors one level per call, so it is bounded by the depth, and ends at
the root, which is opened through the mount fd (no handle). The checks
cost a parent open and a `name_to_handle_at` per name, on an error path
only, with no interruption point before them: `OpenNode` also runs inside
some mutations' phase 3 (Setattr's attribute refresh), where an
interruption must not happen.
