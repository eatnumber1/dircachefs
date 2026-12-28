# Closure's answer to the kernel-tracing note (foreman-8 to foreman-10)

> Written 2026-10-31 on a branch that never landed, and added here on
> 2026-12-28 for F361, less its line numbers. The lanes, branches and drafts
> it names are gone.

Author: foreman-8 (claude-sonnet-5-5), 2026-10-31. Answers the question in
`kernel-tracing-2026-10-31.md` (branch `f10-kernel-tracing-note`, lane-5).

## The unit of mapping is one directory

The closure work (`nondeterministic-test-closure-design-2026-10-31.md`)
computes edges `(state, action, state')` of `formal/dcfs.tla` and the edges a
validated run witnesses. `dcfs.tla` models one directory D, and trace validation
projects a run onto every directory separately (`formal/README.md`, "What a
trace is"). So an edge is a per-directory fact, and the unit stays one
directory. Kernel events that carry a FUSE `unique` or name a directory
(`fuse_request_send`, `lock_rename`) join the dcfs events of that directory.

Events that name no directory and no `unique` (writeback, `jbd2_*`, `xfs_*`,
block I/O) give no edges. They are per-run checks of the model's environment
assumptions (the note's A4 and A5) and are reported apart from the closure:
the subtraction does not use them.

## Model variables nobody observes today

From `formal/README.md` ("What is modelled"), not yet checked in a run. Most
useful first, so that S3 and S4 of the kernel-tracing note cover them first:

1. The backing state a power cut leaves: the model's `bSeq` and its
   crash-consistency regime (which journal transaction was committed at the
   cut; A5).
2. The cache database's durable prefix at a crash: the model's `dbOpts`
   (states since the last fsync). dcfs records its own `CacheMadeDurable`, not
   what the disk kept.
3. The order in which the kernel issued requests against when dcfs read them:
   the `KernelDirLock` assumption (A2 and A6) and the request queue.
4. Kernel dentry and attribute cache hits: requests the kernel never sent, so a
   lookup the model expects may be absent (A1).
5. `FORGET` timing: no kernel event (A1, not checkable).
