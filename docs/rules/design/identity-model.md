---
id: rule-identity-model
kind: local
mechanized: none
audience: [author, protocol, correctness]
strength: rule
section: identity-model
order: 10
layout: block
title: Identity model
index: protocol
index_order: 90
index_text: Identity comes from the backing filesystem, and a row matches a backing object only if inode, generation, handle and birth time agree.
---

The row id of an object must be the node id of the object. When a file handle
holds the generation of the object, the node id must hold the inode number.
When a file handle does not hold the generation, the database must not use a row
id twice.

<!-- background -->

### Node ids

Each backing object dcfs has seen has one row in `inodes`. The row id
(`INTEGER PRIMARY KEY AUTOINCREMENT`, 64-bit) is dcfs's identity for the
object and is the FUSE node id. The root is row 1 (`FUSE_ROOT_ID`), created
with the database. The others are of one of two kinds
(`BackingFilesystem::handle_format`):

- **Made from the inode number**, on ext4, xfs and btrfs, whose file handles
  are an inode number and a generation: 2^62 plus the inode number
  (`kDerivedNodeidBase`). Every cache of the filesystem gives an object the same
  id. An id comes back when the filesystem uses the inode number again, with
  another generation. What dcfs keeps by node id therefore says which generation
  it is of, or is dropped by the insert of the row (`StartClean`).
- **Counted up**, everywhere else. `AUTOINCREMENT` means an id is never handed
  out twice by a database that keeps its committed state.

The ids of 2^62 up tell a handle of a dcfs that counted on every filesystem
(0.4.0 and before) from one of these: it is `ESTALE`. What a node id and a
generation mean is an interface, since NFS clients keep them over an update. A
change of it takes another base.

What a row says of the backing object:

| Column | Meaning |
|---|---|
| `backing_ino` | The backing inode number. |
| `backing_gen` | The backing inode generation (`FS_IOC_GETVERSION`), 0 if unknown. |
| `handle_type`, `handle` | The backing file handle from `name_to_handle_at`. |
| `btime_s`, `btime_ns` | The birth time, when the filesystem reports one. |

Rows are unique on `(backing_ino, backing_gen)`, so hard links to one backing
file share one row. The filesystem is no part of a row: a database serves
one, which the start compares with SOURCE's (see [Filesystem
identity](#filesystem-identity-and-submounts)).

### Generations

The FUSE generation dcfs reports for a node is `inodes.fuse_gen`. The root
reports 0. The pair `(node id, generation)` is what the kernel puts in an NFS
file handle.

With a node id made from the inode number it is the generation in the object's
backing handle, for every file type (`backing_gen` is 0 for symlinks and special
files). It may be 0.

With one that is counted up it is a uniformly random, nonzero 32-bit value drawn
when the row is created (`UpsertInode`, from `Context::rng`). Why random rather
than a counter: under `synchronous=NORMAL`, a power loss
can roll back the last few committed transactions, including a row insert
whose `(id, gen)` was already given to the kernel and on to an NFS client.
`AUTOINCREMENT` would then hand the same id out again. With a counter the
next row would also get the same generation (since `id - gen` would be
constant), and the client's old handle would resolve to an unrelated new
object. With a random generation the reissued id gets a fresh generation,
and the old handle gets `ESTALE`, except with probability 2^-32 per
reissued id. The same argument covers a deleted and rebuilt database, whose
ids restart from 2.

### What users see

`st_ino` is the backing inode number, so hard-link-aware tools (`tar`,
`rsync`, `cp -a`, `find`) behave as they would on the backing filesystem.
The kernel does not require `st_ino` to equal the node id. Directory
listings report the same numbers as `d_ino`, `.` and `..` included (`..`
of the root is the root itself, as for a mount's root). `st_dev` is the
FUSE mount's.
