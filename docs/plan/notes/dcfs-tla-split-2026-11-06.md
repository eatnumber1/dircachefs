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

| Lines | Module | Section | Steward |
|---|---|---|---|
| 1-829 | `dcfs_base` | constants, variables, values, the cache reader, request-step primitives | Gray |
| 830-914 | `dcfs_ns_reads` | readdir, readdirplus, getattr of D | Liskov |
| 915-1006 | `dcfs_phase1` | mutations, phase 1 | Gray |
| 1007-1386 | `dcfs_ns_mutations` | create, D's attributes, unlink, rmdir, rename | Liskov |
| 1387-1533 | `dcfs_sync` | sync point, fsync, write | Gray |
| 1534-1618 | `dcfs_interrupt` | FUSE_INTERRUPT | kernel boundary; Brooks until its sub-foreman exists |
| 1619-1816 | `dcfs_atime` | access times | file semantics; as above |
| 1817-1986 | `dcfs_borndirty` | born-dirty create | file semantics; as above |
| 1987-2515 | `dcfs_steps` | arrival, `RequestStep`, crashes, recovery, shutdown, `Init`, `Next`, `Spec` | Gray |
| 2516-3062 | `dcfs` | properties (general, born-dirty, effect points, replies, rename, interrupts) | Brooks |

The line numbers are those at `origin/main` on 2026-11-06, each cut placed
before a section's boxed header so the header stays with its section (the
correctness review checked every cut falls between complete definitions);
S1 re-reads them.

A module's steward keeps the file; the steward is not the owner of every
definition in it. Durability (Gray) owns the write-through protocol's
definitions and invariants wherever they sit (Main, 2026-11-05, "Decisions"
1 of the [subject split](product-subject-split-2026-11-05.md)): phase-3
recording, phase-1 marking and mutation release in the namespace sections
(`CRec`, `U3`, `RenameMarks`, `R3`), the born-dirty guarantees and durable
marking (`BornDurable`, `FillMarks`, `FCreateFrom`, `FSetSync`,
`FSetFrom`), and the dirty-set properties (`DirtyBeforeChange`,
`ClearOnlyAfterSync`, `RecoveryForgetsDirty`). A change to such a
definition needs Gray's review whoever's module holds it; the namespace and
file-semantics stewards own what their operations show the caller.

## 3. Design

Stage 1 (slice S1) is a pure cut: ten modules in a chain, each extending
the one before, holding the sections above in their order, with not one
definition moved or edited. The last keeps the name `dcfs`, so `MC`,
`Trace`, the known-bug modules and every `.cfg` stay as they are:

`dcfs_base` -> `dcfs_ns_reads` -> `dcfs_phase1` -> `dcfs_ns_mutations` ->
`dcfs_sync` -> `dcfs_interrupt` -> `dcfs_atime` -> `dcfs_borndirty` ->
`dcfs_steps` -> `dcfs`

`dcfs_base` keeps the file's
`EXTENDS Naturals, FiniteSets, Sequences, TLC`; every other module extends
only its predecessor. A chain, and not a
star of subject modules over one base, because the sections reach
backwards across subjects (a namespace mutation calls phase 1; sync reads
the access-time holds), and a pure cut must not move a definition.

Stage 2 is later, and each subject's own: moving a definition to another
module, when a sub-foreman needs it. A move changes no definition's text,
only its module, so its evidence compares the model immediately before and
after the move, not with the pre-split file (section 4.2 is S1's alone):
the set of units (each name with its text, the `ASSUME`s and the
`RECURSIVE` group) is unchanged, every module still defines each operator
after what it uses (SANY parses every root), and the roots resolve the same
names; section 4's items 3 and 4 run again. No move is planned now.

## 4. How it is shown to change nothing

Knowable, not sampled. The claim is scoped: the roots and configurations
that exist under `formal/` at the cut (`MC`, `Trace`, `MClitmus`,
`MCview`, `InterruptReach`, the limitation modules, the known-bug modules
and their `.cfg` files), not any configuration one could write. Its
argument:

1. **The preservation lemma.** For a module M whose body is a sequence of
   units (declarations, `ASSUME`s, definitions, `RECURSIVE` groups), a
   chain of modules M1 -> ... -> Mk with `EXTENDS` only of the predecessor
   (and M1 of M's own standard modules), whose bodies concatenate to M's
   body, defines in Mk the same names with the same meanings, inherits
   every `ASSUME`, and so has the same behaviours for every root that
   extends Mk and every `.cfg` that assigns or replaces names unqualified.
   Its side conditions, checked by hand in the correctness review of this
   note: `dcfs.tla` has no `LOCAL` definition, no module-level `THEOREM`,
   no nested module, no `INSTANCE`, and no reference to its own module
   name; its three `ASSUME`s (lines 96, 155, 1565) stay in the chain; its
   one `RECURSIVE` group (`Choices`, lines 483-488) stays whole in
   `dcfs_base`; no cut falls inside a definition or a comment. No existing
   production `.cfg` uses a module-qualified substitution
   (`Op <- [Module] X`); only checker rejection fixtures under
   `formal/spec_check/testdata/` do.
2. **The cut check (S1's evidence, run once).** A script reads the ten
   modules and verifies, not merely discards, their wrappers: each module's
   name, its one `EXTENDS` (its predecessor; `dcfs_base` the original
   standard modules), and nothing else outside the copied body. It then
   compares the concatenated bodies with `dcfs.tla` at the base commit,
   byte for byte. It is migration evidence, kept with S1's evidence note,
   not a test against later bodies (later model changes must not fail
   it). It gets known-bad self-checks: a dropped line, a moved definition,
   an extra `EXTENDS` and a wrong module name each fail it.
3. **A permanent structural test**, which later changes keep passing: the
   chain is the ten modules in order, each extends only its predecessor,
   the last is named `dcfs`, and every Bazel source list names the same
   modules (item 5).
4. **Corroboration, not proof.** SANY parses every root;
   `//formal/spec_check:spec_check_test` passes; every TLC test passes as
   before (ordinary, known-bug, premise, limitation, litmus, no-stronger,
   interrupt-reach and trace tests, each known-bug test still finding its
   violation); the distinct-state counts of the configurations the
   presubmit runs are equal before and after. Equal counts do not prove
   equal state graphs, and a run that stops at its expected violation
   explores only part of one; the lemma carries the claim.
5. **Bazel and the trace path.** Every source list that names `dcfs.tla`,
   including the mixed lists with `MC.tla` and the `MODEL` list
   (`formal/BUILD.bazel:15-19`), names the ten modules as one literal
   Starlark list (`spec_check_test.py` reads query `srcs` labels as paths
   and does not expand a filegroup). `tlc_test` flattens `srcs` and needs
   unique basenames (`third_party/tlaplus/tlc.bzl:127-130`); the names are
   unique. Both trace rules (`formal/trace.bzl:124,206,374,449`) carry the
   whole chain, and `formal/trace_validate.sh`, which copies only
   `dcfs.tla` beside `Trace.tla` into its TLC directory (lines 243-248),
   copies every module of the list. A nonempty accepted directory trace
   and the existing rejection variants run.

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
  `model_chain.py pick`, no `/dev/kvm` needed). First commit: the
  structural test of section 4.3 and the cut check of 4.2 with its
  self-checks, failing because the ten modules do not exist. Then the
  modules, the Bazel lists, the trace staging, the README section.
  Evidence: section 4's items, in an evidence note. Reviews: the style
  reviewer and a correctness reviewer.
- **S2+.** Moves, each by its subject's owner, when needed (stage 2).
