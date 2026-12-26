---
id: rule-error-worse-than-miss
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: most-useful-result
order: 20
layout: bullet
title: An error is worse than a cache miss
index: code
index_order: 35
index_text: An error is worse for a caller than a cache miss: what dcfs cannot cache it serves uncached, with a warning; it fails a request only where the backing failed it, where success would let the cache later serve something wrong, or where it has no correct answer to give, such as ESTALE or EINTR (russ, 2026-11-17: "errors are more harmful to callers than non-caching."; and on FSYNC: "failing an fsync if dcfs's cache fails to become durable is the correct choice.").
---

When dcfs does not cache an answer, dcfs must return the answer instead of an
error. When dcfs does not cache an answer, dcfs must log a warning. When the
cache does not become durable, dcfs must fail the `FSYNC`.

<!-- background -->

**An error is worse for a caller than a cache miss.** russ, 2026-11-17, ruling
on one such case (a backing `statx` time whose nanoseconds are 1e9 or more,
which dcfs cannot cache): "Log a warning and return the
raw value uncached", and then: "I'd like to generalize that ruling I just made
into something that can get added to our philosophy rules. The reason I ruled
that way is because errors are more harmful to callers than non-caching."

russ, 2026-11-17, on whether a failed durable point should still fail an
`FSYNC`: "Shallowly, an fsync that reports success after dcfs's cache
failed to become durable would be acceptable because that maintains the
"behave like the backing" property. However a failed cache fsync means
that a power loss or other later access can serve incorrect stale data
from the cache, which breaks our correctness property. So failing an fsync
if dcfs's cache fails to become durable is the correct choice."

(A reading, 2026-11-17, not russ's words:)
- When dcfs cannot cache what the backing filesystem reported (a value it
  cannot store, or a refresh it cannot record), it serves the backing's
  answer uncached: it commits nothing of what it could not cache, and logs a
  WARNING (an ERROR where the cause is the cache's own failure to record), at
  most one such line per minute for the whole daemon (one limit shared by
  every case: `backing.h:MayWarnUncached`). A value it cannot store, and an
  old one, go out with an attribute timeout of 0. The backing's own answer
  that only the record failed for keeps the usual timeout: the kernel's copy
  of it is as right as one the cache holds too
  (`DirCacheFS::ReplyTimeoutFor`).
- An entry reply's entry timeout stays dcfs's usual one, forever
  (`dir_cache_fs.cc:kKernelCacheTimeout`): what dcfs could not cache is
  attributes, and the entry timeout covers the name's binding to the
  nodeid, which is the backing's at the reply. When it expires the kernel
  asks only whether the name still leads to the same nodeid and generation
  (fs/fuse/dir.c:fuse_dentry_revalidate (Linux v6.18.68)). dcfs drops what
  it changes from the kernel's caches before it replies ([the kernel's
  cache timeouts](/docs/design.md#the-kernels-cache-timeouts)), so apart
  from a change made outside dcfs, which dcfs does not support, that
  answer does not change. A link of a removed file the kernel still holds
  (an `O_TMPFILE` file) whose record failed (`DirCacheFS::LinkRemoved`)
  leaves the object with no row, but a lookup of the name after the kernel
  has dropped its dentry finds the object its removed record holds and
  gives the same nodeid its row back (row F1632; `UpsertInode`,
  formal/ident.tla:OneObjectOneNodeid). A zero entry timeout costs a
  LOOKUP at every walk of a name and catches nothing.
- dcfs fails a request only where the backing failed it, where answering
  success would let the cache later serve something wrong, or where dcfs
  has no correct answer to give. A failed durable point is the second
  kind, so it still fails an `FSYNC` or `FSYNCDIR` with `EIO`
  ([sync points](/docs/rules/design/sync-points.md)). A handle whose row
  is gone gets `ESTALE`
  ([identity match](/docs/rules/design/identity-match.md)), and a request
  dcfs stopped gets `EINTR`
  ([cancellation](/docs/rules/design/design-cancellation.md)): the third
  kind.
