---
id: rule-bounded-memory
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: bounded-memory
order: 10
layout: block
title: Bounded memory
index: code
index_order: 40
index_text: Bounded memory: a request's working memory is O(1) in the size of what it touches.
---

The working memory of a request must not grow with the size of a file or a
directory. dcfs must not hold a whole directory.

<!-- background -->

A request's working memory is O(1) in the size of the files and
directories it touches: the backing's `getdents64` fills a fixed caller
buffer, and dcfs never holds a whole directory to answer. Total memory is
the configured caches (SQLite's `cache_size`) plus that, times the requests
in flight (one today; bounded by the thread pool once there is one). Sizes
the kernel bounds (names, paths, xattr values up to 64 KiB) count as bounded. The cache database
itself grows with the filesystem by design; the bound is on working
memory. Any exception is a recorded decision with its reason. One case of
the rule: an ENAMETOOLONG answer for an over-long name is not recorded
("Behave like the backing", "Name limits are the backing's"). The backing
checks the length before it reads any directory block (`ext4_lookup`,
`fs/ext4/namei.c:1768-1769`; `fs/xfs/xfs_iops.c:323`;
`fs/btrfs/inode.c:6095`), so asking costs a syscall and no disk I/O (no
spin-up), while recording it would need a new dentry state and a row per
probed junk name, which grows without bound. The model
bounds the items buffered per request (`formal/README.md`, "Changing the
model"), and plan step 26.41 measures allocations at two sizes and holds
the slope at zero.
