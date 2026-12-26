---
id: rule-recovery-rebuilds-state
kind: local
mechanized: none
audience: [protocol, correctness]
strength: rule
section: recovery-rebuilds-state
order: 10
layout: block
title: Recovery rebuilds state and runs the normal code paths
index: protocol
index_order: 135
index_text: Recovery rebuilds the state the previous run had (such as its dirty set, open files and written files' held descriptors), as far as dcfs can observe it, and from then on runs the normal code paths, minimizing branching; a recovery-only branch that a change adds or changes from 2026-12-07 on (Church's reading, 2026-12-07, row F1414, of russ's "Yes" to Brooks's question about later recovery work) states why that state cannot be rebuilt (russ, 2026-12-07, row F1414: "reconstruct as much state as possible and use normal code paths as much as possible. (e.g. minimize branching)").
---

Recovery must rebuild each observable state of the earlier run. After recovery,
dcfs must run the normal code paths. A recovery-only branch must carry a
comment on the reason.

<!-- background -->

**Recovery rebuilds the state the previous run had, as far as dcfs can
observe it, and from then on runs the normal code paths** (russ,
2026-12-07, on step 25.28g's crash repair, row F1414: "The guiding
principle here being to reconstruct as much state as possible and use
normal code paths as much as possible. (e.g. minimize branching)"; asked
whether later recovery work is held to it, russ said "Yes"). The state includes:

- the dirty set, the `dirty` table
  ([power-loss recovery](/docs/rules/design/power-loss-recovery.md));
- the open files, the inodes with an open handle
  (`dcfs/context.h:Context::open_files`);
- the held descriptors of written files
  (`dcfs/dir_cache_fs.h:DirCacheFS::written_`;
  [mmap after close](/docs/design.md#mmap-after-close-held-fd-workaround)).

A removed object's descriptor is not in it: the previous run's exit
closed it, and with no link left there is nothing to reopen.

The rule binds recovery work that a change adds or changes from
2026-12-07 on: a recovery-only branch that such a change adds or changes,
a path that only recovery takes, needs a stated reason why that state
cannot be rebuilt. Today's recovery
(`dcfs/metadata_cache.h:RecoverDirty`,
`dcfs/backing.cc:ProbeRecoveredRows`) keeps the dirty rows and rebuilds
no opens or held descriptors; 25.28g's crash repair is the first work
held to the rule (row F1414).

(The binding to work from 2026-12-07 on is a reading, 2026-12-07, row
F1414, of russ's "Yes" to the question about later recovery work.
The words quoted above are russ's.)

russ gave two examples, on 25.28g:

- "a file close event from a previous dcfs should be treated the same way
  as a file close event from this dcfs, for the purposes of dirty
  handling."
- "Another option is to open all the already-opened files so as to pin
  their inodes in memory, stat them if desired at that time (during
  init), then treat the connection close as the close event for the files
  as normal."

Why (a reading, not russ's words): a branch taken only after a
crash runs rarely, so its bugs are found late, and each one is a second
implementation of a rule the normal path already keeps. Rebuilt state
lets the tested path do the work.
