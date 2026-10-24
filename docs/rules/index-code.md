# Index of code rules

Read this before you change code under `dcfs/`, `bench/` or `tools/`: the design
principles (behave like the backing, bounded memory, root), syscalls, names as
bytes, crashes, timers, retries and branches. Each line is a ratified rule, in
russ's words, or marked as an orchestrator ruling, with the date where there is
one and a link to the section that holds its reasoning. `AGENTS.md` says which
indexes to read for which task.

- Behave like the backing, only faster: the same results, incremental and
  interruptible where the backing is (russ, 2026-10-17).
  [design](/docs/design.md#rule-behave-like-backing)
- Each FUSE operation keeps the contract the backing syscall gives its caller
  (russ, 2026-10-10).
  [design](/docs/design.md#rule-fuse-op-keeps-backing-contract)
- Where the contract allows several answers, give the most useful one (russ,
  2026-10-17: "When there's ambiguity, you should be choosing the most _useful_
  result."). [design](/docs/design.md#rule-most-useful-result)
- Bounded memory: a request's working memory is O(1) in the size of what it
  touches. [design](/docs/design.md#rule-bounded-memory)
- Root is required; there are no unprivileged fallbacks.
  [design](/docs/design.md#rule-root-required)
- Test against the minimum supported kernel, and keep our kernel headers
  matching the tested kernel (russ, 2026-10-18).
  [design](/docs/design.md#rule-test-minimum-kernel)
- Pin the test kernel by major.minor and let the patch version float; no
  from-source kernel build (russ, 2026-10-18).
  [design](/docs/design.md#rule-kernel-pin-major-minor)
- No backward compatibility until the first deployment (russ, 2026-10-10/11:
  "we've never shipped dcfs"). [design](/docs/design.md#rule-no-backcompat)
- File names are bytes; escape them whenever printed (from phase 9).
  [style 1.8](/docs/rules/style/names-are-bytes.md),
  [design](/docs/design.md#rule-design-names-are-bytes)
- Descriptors and handles, never paths, after startup.
  [style 1.8](/docs/rules/style/no-paths-after-startup.md),
  [design](/docs/design.md#rule-fds-never-paths)
- `Context &ctx` first, no globals or `thread_local`, no database transaction
  across a backing syscall. [style 1.8](/docs/rules/style/context-first.md),
  [style 1.8](/docs/rules/style/no-globals.md),
  [style 1.8](/docs/rules/style/no-txn-across-syscall.md)
- No raw syscalls anywhere (russ, 2026-10-07: a firm rule); one thin wrapper per
  syscall, named for its manpage.
  [style 1.5](/docs/rules/style/no-raw-syscalls.md),
  [style 1.5](/docs/rules/style/syscall-wrappers.md)
- A cache database is locked only through `InstanceLock`; flock(2)'s users are
  a golden list (orchestrator ruling, 2026-10-21, under russ's "add a single
  source of truth for the lock").
  [style 1.8](/docs/rules/style/flock-gate.md)
- Prefer pidfds over plain pids (russ, 2026-10-18).
  [style 1.5](/docs/rules/style/pidfds-over-pids.md)
- Syscall fault injection stays link-time (russ, 2026-10-16: "I agree. Revert
  it."). [design](/docs/design.md#rule-link-time-fault-injection)
- No intentional crashes: no `CHECK`, `LOG(FATAL)` or `abort()` in production
  (russ, 2026-10-09). [style 1.6b](/docs/rules/style/no-intentional-crashes.md)
- No timers in the codebase (russ, 2026-10-09: "Timers are inherently
  brittle."): wait on the event. [style 1.11](/docs/rules/style/no-timers.md)
- While working anything goes, but what is submitted obeys the rules (russ,
  2026-10-11). [style 1.11](/docs/rules/style/anything-goes-while-working.md)
- Host-side tools get no blanket exemption from the timer rule (orchestrator
  ruling, 2026-10-16). [style 1.11](/docs/rules/style/timers-host-tools.md)
- No retry loops (russ, 2026-10-10: "if you think one is necessary, come to
  me"). [style 1.12](/docs/rules/style/no-retry-loops.md)
- No statistical methods on things which can be known definitively; a
  system with no documentation or source may be probed and backed off
  (russ, 2026-10-23).
  [style 1.12](/docs/rules/style/no-statistics-on-the-knowable.md)
- Every branch names its reachable cause (russ, 2026-10-10).
  [style 1.10a](/docs/rules/style/reachable-cause.md)
- One way to do each thing (russ, 2026-10-10).
  [style 1.10](/docs/rules/style/one-way-to-do-each-thing.md)
- One abstraction over variants; branching is discouraged, not forbidden (russ,
  2026-10-08). [style 1.10](/docs/rules/style/one-abstraction-over-variants.md),
  [style 1.10](/docs/rules/style/branching-discouraged.md)
- Rely on library defaults and test the ones we rely on (russ, 2026-10-18).
  [style 1.13](/docs/rules/style/rely-on-defaults.md)
- FUSE-only machinery is a fallback with an expiry (russ, 2026-10-11).
  [design](/docs/design.md#rule-fuse-only-fallback)
- No interim compromises toward the coroutine design (russ, 2026-09-27).
  [design](/docs/design.md#rule-no-interim-compromises)
- Mechanize every rule you can, and move logic to compile time (russ, 2026-10-09
  and 2026-10-17). [style 1.1](/docs/rules/style/mechanize-rules.md),
  [style 1.1](/docs/rules/style/compile-time-logic.md)
- A tool or check works from the authoritative model of its input (the
  compiler, `bazel query`, git plumbing, a real parser); text matching only
  where the model cannot answer, with the reason beside it (russ, 2026-10-19:
  "If you want to come up with fewer rules that are more broad, that's ok
  too"). [style 1.1](/docs/rules/style/authoritative-model.md)
- Syscall wrappers, the backing door, crashes, branches and retries, split out
  of larger rules: [Helpers do not live in
  syscalls](/docs/rules/style/syscall-helpers-not-in-syscalls.md) (orchestrator
  ruling, 2026-10-18), [No Backing class](/docs/rules/style/no-backing-class.md)
  (orchestrator ruling, 2026-10-11), [Poisoned state refuses at its
  door](/docs/rules/style/poisoned-state-refuses-at-door.md) (russ, 2026-10-11),
  [Contention is a mutex or an unbounded
  retry](/docs/rules/style/bounded-retry-contention.md) (russ, 2026-10-10), [A
  FUSE operation keeps the backing
  contract](/docs/rules/style/fuse-keeps-backing-contract.md) (russ, 2026-10-10
  and 2026-10-17).
- Conventions derived from the tree, not ratified rules: these texts had no
  marker, date or ruling before the split, so none is russ's ratified wording:
  [Backing syscalls are made only in
  backing.cc](/docs/rules/style/backing-syscalls-only-in-backing.md), [No
  intentional crashes: the checks](/docs/rules/style/no-crashes-mechanized.md),
  [Branching is not error
  handling](/docs/rules/style/branching-not-error-handling.md), [What is not a
  retry loop](/docs/rules/style/not-retry-loops.md), [Existing retry
  loops](/docs/rules/style/existing-retry-loops.md).
