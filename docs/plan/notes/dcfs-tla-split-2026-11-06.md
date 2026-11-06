# Splitting `formal/dcfs.tla` by subject (12.26 item 5), 2026-11-06

Brooks (product). Main decided on 2026-11-05 that this split is Brooks's
first model step after the product moratorium
([subject split](product-subject-split-2026-11-05.md), "Decisions" 3).
This note is its design; the slices at the end carry it out.

## 1. Intent

`formal/dcfs.tla` (3,062 lines) holds the actions and properties of four
subjects in one module: the write-through protocol and crashes (Gray,
durability), namespace operations (Liskov), access times and born-dirty
creates (file semantics), and interrupts (kernel boundary). Each subject
foreman's context is meant to hold its own part of the model (russ,
2026-11-05: "subject matter experts. and carefully controlled contexts").
The split gives each subject a module of its own, so that a subject reads
and changes its module and the shared base, and nothing else.

What it must not change: any configuration's behaviour. Every
configuration explores exactly the states it explores today, and every
known-bug, premise and limitation test fails as it is named to.

What it does not do: 12.26 item 5's own aim, letting Bazel skip
configurations a change does not affect. `RequestStep` disjoins every
request's wrapper and `Next` every global step (`formal/dcfs.tla:2462-2495`),
so every configuration needs every module whatever its `Requests` set.
That aim needs a `Next` assembled per configuration, a change of the
specification's shape, and stays a later item (section 5).

## 2. What the model's structure allows

Facts, from a read-only survey (openai/gpt-6.1-sol, 2026-11-06), checked
against the file:

- The variables are records shared by every subject (`bCur`, `dbCur`, `ps`
  and the rest, `formal/dcfs.tla:237-263`); `vars` lists them all. No
  subject owns a variable, so the variables stay in one module.
- The execution primitives (`Free`, `At`, `Proceeds`, `Reply`, `Then`,
  `Syscall`), the commit and crash-regime helpers and the guard primitives
  are used by every subject's actions, the interrupt semantics included.
- `MC.tla`, `Trace.tla`, `MClitmus.tla`, `MCview.tla`, `InterruptReach.tla`, the
  limitation modules and 62 of the 134 modules in `formal/known_bugs/` reach
  `dcfs` by EXTENDS (of `dcfs`, `MC` or `MClitmus`); no module under `formal/`
  uses INSTANCE of either, and the `.cfg` files replace operators by name
  (`Op <- OtherOp`). Names must not change.
- TLA+ defines every operator before its use, so the file's order is a
  valid dependency order. Cutting the file at its section headers into a
  chain of modules, each extending the one before, keeps every definition
  visible where it was visible before.
- The file is already grouped by subject, in this order:

| Lines | Section | Subject | Owner |
|---|---|---|---|
| 1-830 | constants, variables, values, the cache reader, request-step primitives | shared base | Gray; changes sequenced by Brooks |
| 831-915 | readdir, readdirplus, getattr of D | namespace | Liskov |
| 916-1006 | mutations, phase 1 | write-through protocol | Gray |
| 1007-1387 | create, D's attributes, unlink, rmdir, rename | namespace | Liskov |
| 1388-1534 | sync point, fsync, write | write-through protocol | Gray |
| 1535-1619 | FUSE_INTERRUPT | kernel boundary | kernel-boundary sub-foreman; Brooks until it exists |
| 1620-1817 | access times | file semantics | as above |
| 1818-1987 | born-dirty create | file semantics | as above |
| 1988-2515 | arrival, `RequestStep`, crashes, recovery, shutdown, `Init`, `Next`, `Spec` | write-through protocol | Gray |
| 2516-3062 | properties (general, born-dirty, effect points, replies, rename, interrupts) | each property its subject's | the module's owner is Brooks |

The line numbers are those at `origin/main` on 2026-11-06; S1 re-reads
them, and cuts only at a section's header comment.

## 3. Design

Stage 1 (slice S1) is a pure cut: ten modules in a chain, each extending
the one before, holding the sections above in their order, with not one
definition moved or edited. The last keeps the name `dcfs`, so `MC`,
`Trace`, the known-bug modules and every `.cfg` stay as they are:

`dcfs_base` → `dcfs_ns_reads` → `dcfs_phase1` → `dcfs_ns_mutations` →
`dcfs_sync` → `dcfs_interrupt` → `dcfs_atime` → `dcfs_borndirty` →
`dcfs_steps` → `dcfs`

A chain, and not a star of subject modules over one base, because the
sections reach backwards across subjects (a namespace mutation calls phase
1; sync reads the access-time holds), and a pure cut must not move a
definition. Each module's owner is the table's.

Stage 2 is later, and each subject's own: moving a definition to the
module of the subject that uses it, when a sub-foreman needs it, under the
same proof as stage 1 (section 4). No move is planned now.

## 4. How it is shown to change nothing

Knowable, not sampled:

1. The cut is textual. A check, run once in S1's evidence and kept as its
   test, reads the ten modules, drops each one's module line, its
   `EXTENDS` of the previous module and its closing line, and compares
   the rest, concatenated, with the old `dcfs.tla` at the base commit,
   byte for byte. Equal bodies under the same root name mean the same
   definitions in the same order: the same specification, so the same
   states for every configuration.
2. SANY parses every root (`MC`, `Trace`, `MClitmus`, `MCview`,
   `InterruptReach`, each known-bug and limitation module), and
   `//formal/spec_check:spec_check_test` passes.
3. Every TLC test passes as before: the ordinary configurations, the
   known-bug and premise tests (each still finds its violation, as its
   target asserts), the limitation, litmus, no-stronger and interrupt-reach
   tests and the trace tests. The distinct-state counts of the configurations
   the presubmit runs are recorded before and after, and are equal.
4. Bazel: every `srcs = ["dcfs.tla"]`, the `MODEL` list
   (`formal/BUILD.bazel:15-19`) and the trace runfiles (`formal/trace.bzl`)
   name the ten modules through one list, so a new module is added in one
   place. `tlc_test` flattens `srcs` and needs unique basenames
   (`third_party/tlaplus/tlc.bzl:127-130`); the names above are unique.

## 5. Later

- Per-configuration `Next` (12.26 item 5's own aim): each subject module
  exports its part of `RequestStep`, and a configuration's root disjoins
  only the parts its `Requests` set reaches. It changes which states some
  configurations explore, so it needs its own model argument; not now.
- `formal/README.md` gains a short "Modules" section in S1 naming the
  chain and the owners, and each section of the README that cites
  `dcfs.tla` line numbers is checked in S1.

## 6. Slices

- **S1. The cut** (Brooks dispatches it; a worker on a free route through
  `model_chain.py pick`, no `/dev/kvm` needed). First commit: the check of
  section 4.1, failing because the ten modules do not exist. Then the
  modules, the Bazel list, the README section. Evidence: section 4's four
  items. Reviews: the style reviewer and a correctness reviewer.
- **S2+.** Moves, each by its subject's owner, when needed (stage 2).
