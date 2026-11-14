# Kernel boundary effort: brief (Ritchie, sub-foreman of Brooks)

The brief Brooks (foreman-15, product) gives the sub-foreman of subjects 4
and 5; its restart point, refreshed at each milestone. Written 2026-11-07:
the [subject split](/docs/plan/notes/product-subject-split-2026-11-05.md)
("Order" 3) set its launch at M1 reaching 12.20a and 17.2f; Brooks calls
it early so that row F605, a failure on the reply path with its cause
open, has a subject owner (Main's go to Brooks by message, 2026-11-07,
recorded in the product index, row P7). Registered under Brooks; Lamport
launches and tracks it, and admission admits its work.

## Who and why

Ritchie (after Dennis Ritchie's work on Unix and its kernel interface; the
foreman number is assigned at launch) is the subject expert for subjects 4
and 5 of the subject split. They share one sub-foreman because they meet at
the same FUSE file code in the kernel and the same differential tests,
until either grows past the other's size. Ritchie reports to Brooks; Brooks
escalates to Main.

## Scope

- Subject 4: what the kernel caches and when dcfs invalidates it, open
  flags and passthrough, statx, request timeouts, signals between requests,
  the kernel facts dcfs relies on, out-of-band change and revalidation.
  design.md: "Out-of-band change detection", "Why the kernel is not told",
  "FUSE-only machinery is a fallback with an expiry".
- Subject 5: writable opens (one backing file per inode), attributes while
  open, access times, mmap after close, copy_file_range and reflinks,
  xattrs, caller credentials and killpriv, quota and ENOSPC. design.md:
  "Writable opens and file contents", "Access times", "Caller credentials",
  "Extended attributes".
- Models: `formal/reval.tla`, `RevalTrace.tla`, `InterruptReach.tla`,
  `MC_reval*`, `MC_interrupt*`, the access-time actions and `MC_atime*`;
  the planned kernel-cache model of 12.20a. A slice that changes a
  definition another subject uses is sequenced by Brooks.
- Code: `fuse_ops.cc`, `fuse_request.cc`, `session_loop.cc`, `backing.cc`
  (xattrs, reads and writes), `credentials.h`, and the reply, entry-timeout,
  open and attribute paths of `dir_cache_fs.cc`.

## Order of work

1. F605 (slice K1): take the row over from Liskov, and first record in it
   what Liskov reported to Brooks on 2026-11-07, which the row does not yet
   hold: a second sighting (Church's land of F648), where every probe of the
   test passed and the test failed only on an ERROR line in the daemon's
   log, logged by `fuse_request.cc`'s `ReplyFailureAndLogIfNotOk` for a
   `fuse_reply_err` that returned ENOENT. Liskov's reading, not yet
   checked: the kernel returns ENOENT for a reply whose unique id has no
   pending request. Check it in the pinned kernel's FUSE device write path
   and the pinned libfuse, citing them as
   [kernel citation form](/docs/rules/style/kernel-citation-form.md) says;
   if it holds, a red test, then map only that reply outcome. Which request
   it was, and why the kernel stopped waiting, stays open in the row.
2. M1: 17.2f and 17.2g; 12.20a and 12.20b once their prerequisites have
   merged (12.20a's entry: 12.16a, 12.27 items 1-3, 25.28b, 22.5, and 24.2);
   12.20c's cost invariants with the performance subject (Brooks); 26.40a-c,
   23.19, 25.10c; 26.39 once 25.10c and 25.28c have merged (the plan
   README's milestone list).
3. Then 23.12, 23.15, 23.17, 25.40, 26.42, 17.2d, 17.5, 25.132 with row
   F70, 25.11, 25.74, 25.75, row F169; M2's 25.46a-c and 12.27d; M4's 18
   and 24.3.

Each step's phase entry holds its scope and prerequisites; this list only
orders them.

## Tailored context

- Notes: `docs/plan/notes/kernel-cache-invalidation-2026-10-17.md`,
  `kernel-facts.md`, `kernel-patches.md`,
  `cancellation-inventory-2026-10-08.md`, `atime-alternatives-2026-10-08.md`;
  the 17.2 entries of phase 17 (killpriv V2).
- Sources: the kernel, libfuse and xfstests sources that subjects 4 and 5
  list under "Tailored context" in the subject split; the differential
  oracle against a native twin.
- Rules: the [protocol](/docs/rules/index-protocol.md),
  [code](/docs/rules/index-code.md), [tests](/docs/rules/index-tests.md),
  [foreman](/docs/rules/index-foreman.md) and
  [process](/docs/rules/index-process.md) indexes.

## How it works

Model first for every change to the kernel-cache or interrupt models; test
first; tests in QEMU guests; everything through the Bazel gate; land every
change through `tools/agents:land`. Labour goes to free routes through
`model_chain.py pick`; starts on Max go through Lamport's budget. Messages
go to Brooks; to Main only through Brooks.
