---
id: rule-fuse-op-keeps-backing-contract
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: fuse-op-keeps-backing-contract
order: 10
layout: bullet
title: FUSE op keeps backing contract
index: code
index_order: 20
index_text: Each FUSE operation keeps the contract the backing syscall gives its caller (russ, 2026-10-10).
---

When a syscall is atomic, the FUSE operation of the syscall must be atomic.
dcfs must not report an internal conflict. A comment on a contract must cite
the source of the contract.

<!-- background -->

**Each FUSE operation keeps the backing's contract.** russ, 2026-10-10:
"for each fuse operation, I prefer you implement the same contract that
the backing fs implements. If it's ERANGE-on-races with the backing store,
then ERANGE-on-races for us. If the syscall is supposed to be atomic (like
`rename`), then ours _must_ be atomic (even if that means an infinite retry
loop internally)." So the question for any race is: what does the syscall
promise its caller on a native filesystem? `listxattr`/`getxattr` promise
nothing across a concurrent writer and answer ERANGE; dcfs answers ERANGE.
`rename` promises atomicity (rename(2): "If newpath already exists, it
will be atomically replaced, so that there is no point at which another
process attempting to access newpath will find it missing"; a rename
either happened or did not); dcfs's own bookkeeping may never turn that
into an EAGAIN or a partial answer, so an internal conflict is resolved
by waiting or by retrying without bound, never reported. `readdir`
promises no snapshot (POSIX readdir: "If a file is removed from or added
to the directory after the most recent call to opendir() or rewinddir(),
whether a subsequent call to readdir() returns an entry for that file is
unspecified"; getdents64(2) says nothing about consistency across calls):
entries added or removed during a listing may or may not appear, and dcfs
owes no more. `unlink` has no atomicity claim here: neither unlink(2) nor
POSIX promises more than that the name is removed, so a stronger claim
needs a source or a native differential test first. Every contract claim
cites its source where it is written (POSIX text, a man page, or the
kernel code path) and, where it can be measured, a native differential
test (the same operations with dcfs out of the loop) backs it: an
unsourced claim of atomicity is how a whole-directory snapshot got built
where `getdents64` streams pages. A comment at each such site names the
contract it keeps and where it is written. Behaving like the backing, only
faster, is `docs/design.md`'s "Behave like the backing, only faster"; 22.7
(streamed directory population) builds on this paragraph. A claim about
what a signal does inside one syscall (EINTR when a signal arrives during
the call) may rest on the kernel code path alone when no deterministic
native test can place the signal, since a racy test would break
load-agnosticism; the citation names the kernel path and its version
(ruling of 2026-10-18, from the 22.5 round 3 style review).
