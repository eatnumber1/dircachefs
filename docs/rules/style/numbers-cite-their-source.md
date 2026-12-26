---
id: rule-numbers-cite-their-source
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.1
order: 130
layout: bullet
title: Every number cites its source
index: style
index_order: 110
index_text: Every bound, limit or size constant says where its value comes from: a kernel or man-page contract cited at its source, a measurement, or russ's ruling; "headroom" is not a source (russ, 2026-10-20: "Agreed").
---

The comment of a limit must cite the source of the limit.

<!-- background -->

**Every bound, limit or size constant says where its value comes from**
(russ, 2026-10-20: "Agreed"). The source is a kernel or man-page contract
cited at its source, a measurement, or russ's ruling. "Headroom" is not a
source. Reviewers ask where each number comes from. The history that
prompted it: `ReadLinkAt` in `dcfs/backing.cc` grew a doubling loop capped
at `PATH_MAX*4` (added in 1.2, 308dcb7a). Nothing cited that cap, and
4.14's own commit message says a real kernel cannot reach it. Reading a
symlink has no `PATH_MAX` cap in the kernel (`readlink_copy`,
`fs/namei.c`); the filesystem bounds it. A number with no source is a
defect, and a branch only a fake reaches is dead code until it cites its
real cause.
