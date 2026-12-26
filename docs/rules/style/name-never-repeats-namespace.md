---
id: rule-name-never-repeats-namespace
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.3
order: 30
layout: block
title: A name never repeats the namespace
index: style
index_order: 310
index_text: A name says what distinguishes the thing and never repeats the namespace: no identifier in `dcfs/` begins with `Dcfs` (step 25.14).
---

A dcfs name must not repeat the namespace. A name must state the difference
from a similar name.

<!-- background -->

**A name says what distinguishes the thing from its siblings, and never
repeats the namespace.** The function now called `ProducedErrnoToStatus`
was `DcfsErrnoToStatus` until 25.14. It exists beside `ErrnoToStatus`
because the two differ in origin: `ErrnoToStatus` forwards a syscall's
answer, the other builds an errno dcfs itself chose (25.3). "Dcfs" named
neither; inside `namespace dcfs` it was the namespace said twice. The
distinguishing word goes in the name: `ProducedErrnoToStatus` beside
`ErrnoToStatus` (matching the predicate `ProducedByDcfs`, where "Dcfs"
is the contrast with the backing filesystem, not a prefix). Rule: an
identifier in `dcfs/` production code does not begin with `Dcfs`; a
project-name word elsewhere in a name is allowed only as a contrast with
something that is not dcfs (`ProducedByDcfs`, the `fuse.dcfs` mount type)
and the comment says what it contrasts with. Mechanically: `repo_shape.py`
refuses identifiers matching `^Dcfs[A-Z]` in `dcfs/*.h` and `dcfs/*.cc`
(25.14; the two names it was written against, `DcfsErrnoToStatus` and
`DcfsMountDevice`, are renamed).
