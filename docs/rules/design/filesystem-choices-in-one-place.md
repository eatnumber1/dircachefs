---
id: rule-filesystem-choices-in-one-place
kind: local
mechanized: [repo_shape:filesystem_choices]
audience: [author, correctness]
strength: rule
section: general-design
order: 31
layout: block
title: What depends on the file system stands in one place
index: code
index_order: 308
index_text: What dcfs does differently for one file system stands in one place, beside a generic way that works on any (russ, 2026-12-23).
---

**What dcfs does differently for one backing file system stands in one place,
as an exception to a generic way that works on any.**

<!-- background -->

russ, 2026-12-23: "Let's introduce a fourth filesystem besides ext4/btrfs/xfs:
posix (or generic Linux, if you prefer). We keep building out
filesystem-specific things, which is fine as we can be more efficient that way,
but I want to have a systematic way to ensure that dcfs works on any
filesystem, not just the ones we listed, even if we have to have a few more
spinups in the generic case."

`repo_shape:filesystem_choices` refuses, in the product code of `dcfs/`, a file
system's magic number or constant (any `..._SUPER_MAGIC` but procfs's and
fusectl's, `BTRFS_...`) and a string that begins with its name. The places of 2026-12-23 are counted in
`tools/repo_shape_filesystem_choices.txt`, which only shrinks. Not a choice,
and allowed: `ioctl_requests.h` (the request numbers), `xfs_generation.cc` (one
more request, which it wraps), `cache_fs_regime.*` (the cache's own disk), the layer options of `mounts_below.cc` and the tmpfs that
`superblock_probe.cc` mounts for itself. Not seen: a file system whose name is
not in the check's list (`FS_NAME_RE`), a number computed at run time, and code
that is one file system's by content but not by name.
