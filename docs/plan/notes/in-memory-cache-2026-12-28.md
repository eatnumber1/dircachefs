# What dcfs's cache adds when it is in memory (step 27.2, 2026-12-28)

russ: "why cache inmemory twice?" This measures what dcfs's cache answers that
the kernel's own caches do not, with the database on a tmpfs and on a disk, and
what the kernel could answer itself.

## Findings

1. **A tmpfs needs no choices of its own.** Requests, disk reads and times are
   the same with the database on a tmpfs and on ext4, since SQLite reads that
   from the page cache too. What helps one helps the other, so there is nothing
   to detect with `statfs`.
2. **The two caches hold different things for long.** While the kernel holds a
   name, a missing name or attributes, dcfs is not asked at all. Once the kernel
   evicts them, dcfs answers with no disk read, where the source alone reads the
   disk. That is what the second copy is for.
3. **Listings are the exception.** The kernel keeps none of them, so every
   repeated listing asks dcfs. If dcfs let it (`FOPEN_CACHE_DIR` with
   `FOPEN_KEEP_CACHE`), a repeated listing of 10,000 names would take 0.32 ms
   in place of 12.2 ms, and of a directory of 5 names 32 us in place of 199.
4. **`FOPEN_KEEP_CACHE` for files gains nothing**: a passthrough open reads
   through the backing file's page cache, and the FUSE file's is empty.
5. The timeouts of names and attributes are infinite already (26.40).

## Numbers

Median time of one operation. "Kept" is a repeat with the kernel's caches as
they are; "evicted" is after `echo 3 > /proc/sys/vm/drop_caches`.

| Operation | Source alone | dcfs, tmpfs | dcfs, ext4 | dcfs, tmpfs, kernel keeps listings |
|---|---|---|---|---|
| `stat` of a name, kept | 0.61 us | 0.42 us | 0.51 us | 0.42 us |
| `stat` of a missing name, kept | 0.29 us | 0.30 us | 0.30 us | not measured |
| list 10,000 names, kept | 1.24 ms | 12.2 ms | 12.5 ms | 0.32 ms |
| list 5 names, kept | 1.7 us | 199 us | 194 us | 32 us |
| open, read, close, kept | 0.85 us | 101 us | 107 us | not measured |
| `stat` of a name, evicted | 3.4 us | 34 us | 33 us | not measured |
| `stat` of a missing name, evicted | 1.8 us | 31 us | 30 us | not measured |
| list 10,000 names, evicted | 6.3 ms | 12.7 ms | 12.1 ms | 14.5 ms |
| list 5 names, evicted | 39 us | 240 us | 230 us | not measured |

Disk reads after an eviction, for the whole set: the source alone read 88 times
for 10,000 `stat`s, 68 for 10,000 missing names, 68 for the listing of 10,000
and 1,034 for 1,000 small directories. dcfs read 0 times for each. The source
here is an image on a fast virtual disk, so the times of "source alone,
evicted" are far below a hard disk's.

## How much memory the database takes

For the tree of 16,003 names below, on a tmpfs, polled every 10 ms:

| After | `a.db` | `a.db-wal` | `a.db-shm` |
|---|---|---|---|
| a `stat` of every name | 3.6 MB | 4.2 MB | 32 KB |
| then a `chmod` of all 15,000 files | 5.5 MB | 4.2 MB | 32 KB |
| the unmount | 5.5 MB | gone | gone |

The tmpfs held 9.5 MB at most. The log did not grow past 4.2 MB, which is
SQLite's checkpoint at 1,000 pages. An update that converts the cache does so
in one transaction, whose changed pages stay in the log until it commits, so
the log may then grow to about the size of the database: this is read from
`dcfs/migrate.cc`, not measured.

## What keeping listings in the kernel would need

The kernel drops a kept listing when the directory's mtime differs or when it
made the change itself (`fs/fuse/readdir.c:fuse_readdir_cached`,
`fs/fuse/dir.c:fuse_dir_changed`; Linux v6.18), and it empties one at each open
without `FOPEN_KEEP_CACHE` (`fuse_dir_open`). Read there, not tested
(row F3259):

- **Access times.** dcfs stamps a directory's access time at each READDIR
  (docs/design.md, "Directories and symlinks: stamped in the cache only"), and a
  kept listing sends none. OPENDIR still comes, so dcfs could allow it only for
  an open at which no stamp is due: never under strictatime, and under relatime
  from the second listing on.
- **The inode number of "..".** A directory moved to another parent keeps its
  mtime, so its kept listing would show the old parent's number.
- **Changes that failed halfway**, which dcfs answers today by dropping
  attributes, and a change behind dcfs's back: the kept listing must go too.
- `formal/kcache.tla` has names and attributes, and would need listings first.
- An evicted listing costs 14% more, for the copy, and the kernel's copy takes
  about 32 bytes a name, which it can evict.

## How it was measured

In a cloud VM (4 CPUs, 15 GB, Linux 6.18.44, FUSE passthrough granted), not in a
QEMU guest: emulation without KVM would have distorted the times. The source was
ext4 on a loop device: one directory of 10,000 empty files and 1,000 directories
of 5 small files. A C program timed whole passes over the set, 4 to 20 of them
after one that did not count. Requests came from `dcfs stats` and disk reads
from the device's `/sys/block/*/stat`. In the last column the evicted listing,
the kept listings and `stat` are from a second run, as is the tmpfs column's
figures for the kept `stat` and the listings.

The daemon was dcfs at 07891d1 with two throwaway changes. One set the two open
flags when an environment variable asked for it. The other left
`CAP_SYS_RESOURCE` out of the start's check of privileges, because the VM does
not grant it; nothing measured here uses it. Neither is on any branch.
