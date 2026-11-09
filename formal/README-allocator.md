# The F-number allocator model

`allocator.tla` models `tools/agents/dashboard_lanes.py` allocation versus
queue drain, not the filesystem protocol or the whole foreman. Commands are
atomic dashboard-lock transactions: concurrency is operation interleaving,
not two unlocked max reads. No fairness is required for prefix safety, and
the clerk need not commit before the next allocation.

## Source map

The implementation read for this model is the lane's base `16a026d4`
(allocator code identical to fetched `origin/main` at `1b7d9ee2`).

| Model | Source in `tools/agents/dashboard_lanes.py` |
|---|---|
| Whole `Allocate`, `Drain`, `AddUnrelated` commands | `main:2576-2584` holds the same lock for both subcommands |
| `Taken`, `Maximum` | `f_number_max:2293-2308`, maximum of issued, main metadata, queue tokens, last-brief tokens, main/lane branch labels, and zero |
| `issued` | `issued_f_numbers:2244-2250`, logical contents of `f_numbers.issued` |
| `Allocate` | `f_number:2324-2345`, append/close issued and return `max+1`; the model still also queues the number, which the code no longer does (F524, Left) |
| `queued`, `unrelated` | `clerk_items:2168-2174`, `clerk_add:2177-2188`; non-F text still makes the queue nonempty |
| `Drain`, `EmptyDrain`, `lastBrief` | `clerk_drain:2191-2209`; a nonempty drain replaces the saved brief and empties the queue; an empty drain changes nothing. The model lacks the skip of F524: the code drops add-row items whose id main has and, when none is left, deletes the queue without a brief or marker (Left in F524) |
| `rows`, `SeedSubjects` | `merged_f_numbers:2253-2271`: followups **row IDs**, not all table text; merged step-subject labels, not arbitrary mentions |
| `SeedMainBranches`, `SeedLaneBranches` | `branch_f_numbers:2274-2290`: labels in the main repository and lane clones with `.git` |
| `readStatus`, `ReadsOK` | `run_git:2237-2241`, `merged_f_numbers`, `branch_f_numbers`, exception handler `main:2594-2604`; failed reads give **no number**, even though the CLI exits zero |
| `inflight`, `ClerkCommit` | Outstanding work from a returned drain brief and its eventual followups row; allocator reads committed main metadata, never the clerk's private work |

`inflight` is a set of outstanding row obligations, not a queue the allocator
can read. Commit order and batching are abstracted; committing one row at a
time also admits the tested delay with no commit at all. `rows` only grows in
these runs. Subject and branch sets are fixed external snapshots, not modeled
Git commits/ref updates. Successful Git and regex/token parsing are assumed
correct and abstracted to sets. A missing followups file means empty rows;
it is **not** the `mainError` read outcome. Directories without `.git` add no
lane metadata; a participating lane's Git error refuses allocation.

## The historical counterexample

Git history in this repository distinguishes three versions:

- `80b8ae55`: initial allocation checks rows, queue and main branches, not the
  saved brief; one drain can hide a number.
- `90a42e5c`: post-fix allocation also reads the most recent brief, but no
  permanent issued store. **This is the primary historical rule modeled.**
- `88ab2d36`: adds permanent issued numbers, merged step subjects and all
  lanes' branches; `58c37fba` makes participating-lane Git failures fail closed.

With main row F2 and three permitted allocation returns, TLC's first raw,
unmasked run gave this shortest counterexample (status **12**, `NeverTwice`):

1. Allocate F3: queue `{3}`, returned history `<<3>>`.
2. Drain: queue empty, saved brief `{3}`, clerk work `{3}`.
3. Enqueue unrelated text: **nonempty queue with no F token**.
4. Drain again: saved brief becomes empty; clerk work still `{3}`.
5. Allocate F3 again: returned history `<<3, 3>>`, main rows still `{2}`.

An empty drain does not erase a brief. The fixed model follows precisely the
same path but returns F4, with issued `{3,4}`. The paired
`allocator_replacement_reachable_test` requires that exact state to be
reachable, so safety cannot pass by silently forcing an early clerk commit.

## Properties and bounded checks

- `NeverTwice`: distinct positions in the return history hold distinct
  numbers. It is not final-queue uniqueness or set membership.
- `TypeOK`: state shapes and finite-run bounds.
- `IssuedCoversReturns`: every returned number remains in issued.
- `WorkAccounted`: queued, saved and outstanding F tokens came from returns
  in this harness (which adds only non-F external text).
- `FailClosed`: the observation `unsafeReadReturn` never records an allocation
  return while a main or lane metadata read fails. Neither observation enters
  allocator selection or guards.
- `IssuedMonotone`: normal commands and clerk commits never remove issued
  numbers.
- `SelectionAboveKnown`: each return exceeds **all** currently known numbers,
  including independent metadata sources, not just prior returns.

`MC_allocator.cfg` preserves the original seeds, three-return bound,
interleavings and `NeverTwice` formula from the red commit. The fixed model
adds issued storage and its checks; it does not weaken that property. The
other safety configurations isolate missing followups, a merged step subject,
a main branch, and a lane branch. Each explores 432 distinct states / 2,096
generated states (one worker, measured 2026-10-28). Three returns cover
F3/F4/F5, or F1/F2/F3 with no initial metadata. Allocation stops at the bound;
there is no modulo, ID wrap, `VIEW`, or state-pruning constraint.

The model's own tests use `testonly/AllocatorScenario.tla`:

| Target suffix | Expected result |
|---|---|
| `known_bug_allocator_brief_only_test` | Historical rule: `NeverTwice`, TLC 12 |
| `known_bug_allocator_forget_issued_test` | Append still happens, but selection ignores issued: `NeverTwice`, TLC 12 |
| `known_bug_allocator_ignore_read_failure_test` | Remove the read-success guard: `FailClosed`, TLC 12 |
| `allocator_replacement_reachable_test` | Deliberately false `ReplacementUnreachable`, TLC 12; the fixed F4 return is reachable |

Run the literal `//formal:allocator_test` and `//formal:allocator_*_test`
targets above, the three literal `//formal:known_bug_allocator_*_test` targets,
and `//formal/spec_check/...`. `third_party/tlaplus/tlc.bzl` documents the
existing test API, resource classes and exact-violation checking;
`third_party/tlaplus/README.md` and `formal/README.md` ("Changing the model")
document `tlc_args = ["-coverage", "1"]`. These pure host checks use the
`small` resource class (one worker, 512 MiB heap), not QEMU. The main target
prints action coverage: allocation, nonempty drain, unrelated enqueue, delayed
commit, read-outcome change, and empty-drain stutter all execute. No new TLC
framework, coverage baseline, or runtime trace instrumentation is introduced.

## Limits

This is exhaustive finite model checking, **not** an unbounded theorem.
Seeds here are positive IDs and at most one external source is nonempty in
each safety configuration. Real allocation uses unbounded Python integers;
the three-return bound is a checking budget, not a production limit.

The shared dashboard lock and intact, monotonically retained logical issued
file are assumptions about normal commands. The model does not prove flock,
cross-process lock-path agreement, metadata parsing, arbitrary external row
or branch edits, queue text parsing, invalid input handling, or all filesystem
read/write error prefixes. In particular append/close has **no fsync**: process
crashes, power loss, torn writes, file deletion/corruption and filesystem
durability are excluded. No mutation arbitrarily erases issued to manufacture
a duplicate. There is no claim that this is a crash-safe persistent allocator.

`f-number check`, its manually seeded exception, branch-only versus issued
dispatch readiness, and foreman dispatch are outside this model. A branch
label reserves selection space; it is not evidence of allocator issuance.
The existing Python `FNumberTest` tests those contracts and the corresponding
real sandbox allocator operations, including concurrent processes and the
same two-nonempty-drain regression. No live allocator or clerk queue is used.
