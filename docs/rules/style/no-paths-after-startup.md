---
id: rule-no-paths-after-startup
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 1.8
order: 30
layout: bullet
title: No paths after startup
index: code
index_order: 110
index_text: Descriptors and handles, never paths, after startup.
---

After startup, dcfs must reach an object by a descriptor or a file handle.
After startup, dcfs must not use a path.

<!-- background -->

**No paths after startup.** Objects are reached by descriptor or file
handle (`FileHandle::Open`); a child is `openat(dir_fd, name, ...)`, never
a joined path. Only startup uses a path (SOURCE, the cache database).
