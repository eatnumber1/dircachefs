# Apalache on dcfs's TLA+ models: a trial

Written by: Claude Opus 5.6 (claude-opus-5-6), 2026-12-28, for step 12.29
part 1. Everything below was run, unless it says otherwise, with Apalache
0.63.0 (the release's `apalache.tgz`, whose SHA-256 matches the release's own
list) and the pinned TLC 1.7.4, on a cloud VM with 4 cores and 15 GB. The
models are those of main at 80e9c866b; the copies with annotations are not in
the repository.

## Answers

**(a) Does it typecheck our models?** Yes, with work. `ident.tla` with
`MC_ident`'s constants needs 114 type annotations. `dcfs.tla` and its modules
need about 270, and three operators rewritten.

**(b) Does it prove an invariant at every bound?** Yes, for two small models,
in under 10 s each. `full_cache` keeps its three invariants for any number of
reads, crashes and full disks. `writeback_clock` keeps both of its invariants
for any setting of the clocks that meets three conditions. The second proof
found a wrong sentence in `formal/README.md`. No proof was tried for
`dcfs.tla` or `ident.tla`.

**(c) Is its bounded check faster than TLC?** No, it was slower on every
model tried. It gives 12.26 nothing.

## Recommendation

- Do not use Apalache for bounded checks, nor on `dcfs.tla` or `ident.tla`.
- Do use it for a small model whose bounds are numbers (clocks, counts,
  versions), where an inductive invariant removes the bounds.
- Whether the two proofs become tests is russ's to decide: row F4010 left
  Apalache out of the gate. As tests they need a pinned download of 192 MB and
  type annotations in the two models themselves (comments, which TLC ignores).
  They would take seconds.

## (a) The types

No model passes as it is: each one stops at the first constant or variable
without a type. Four (`gone_rows`, `names_below`, `cachefs_wal`, `spinup`) do
not even parse, because Apalache's parser is newer than TLC 1.7.4's and wants
parentheses in `SUBSET a.b` and `UNION {..} \union x`.

`dcfs.tla` also needed these changes in the copy:

- `Obj(i)` builds a name with `ToString`, which Apalache does not have. A
  `CASE` over the names replaces it.
- `Choices` is recursive, and Apalache takes no recursion. It is a stub in the
  copy, so the copy does not have the ext4 regime.
- `Squash` and `ForceKinds` became folds.
- To check it and not only type it, `LET x == CHOOSE x \in S` needs another
  name inside (Apalache takes it for recursion), and the ranges that depend on
  a constant need the constant's value.

## (b) The proofs

An inductive invariant is one that holds at the start and that every step
keeps, from any state at all where it holds and not only from a reachable one.
Two checks of length 0 and 1 then cover behaviours of every length. The
invariants that the models have are not inductive alone; each proof adds the
facts that make them so.

**`full_cache`** ([FullCacheInd.tla](apalache-trial-2026-12-28/FullCacheInd.tla)).
`RowTrue`, `NoNeedlessForget` and `UnrecordedHasNoMark` hold with `MaxReads`,
`MaxDowns` and `MaxFills` any natural numbers, and with either `InitVersion`.
TLC checks 3 million states of one choice of them. It took about ten rounds to
find the 18 facts it adds: each round, Apalache shows a state that keeps the
invariant and a step that breaks it, in 3 to 4 s. Two checks that the proof is
not empty:

- Each of the ten `known_bugs/full_cache_*` breaks the step.
- TLC finds the added facts true in every state of `MC_full_cache` and
  `MC_full_cache_upgrade`.

**`writeback_clock`**
([WritebackClockInd.tla](apalache-trial-2026-12-28/WritebackClockInd.tla)).
`NeverWakes` and `NotSooner` hold for any expiry, flusher period, commit
interval, write time, spin-down and wait, if:

1. the wait is at least the expiry and one flusher period,
2. the commit interval is shorter than the wait,
3. the wait is shorter than the spin-down.

Without any one of the three the step fails. Two limits: the proof has one
expiry that does not change, so it says nothing of an administrator who
changes the setting; and at most four changes have a row when a step begins.
Eight pass too. Each fact is about one change and the clocks, so I expect no
number to matter, but that is an argument and not a check.

**What condition 2 found.** `formal/README.md` said that a wait of 35 s to
57.5 s is right "whatever the commit interval". It is not when the commit
interval is as long as the wait or longer, as with `commit=60`: a change of
metadata alone is then still in memory when the point comes, and the point
wakes the sleeping disk. TLC agrees: `MC_writeback_clock_capped` with
`CommitEvery` of 24 ticks (60 s) and one change violates `NeverWakes`. Every
configuration we have uses 30 s or less. The sentence is corrected.

dcfs waits for the expiry, the flusher's period and 10 s (`kAfterTheKernel`),
45 s with the defaults, and does not read the commit interval. So it can wake
a disk on a backing mounted with a commit interval of 45 s or more. With
`commit=60` the effect should be small, because the filesystem's own commit
would wake the same disk soon after. With a long interval it is not: several
points can come before one commit, and each wakes the disk, where the kernel
would wake it once. In the second read of this note, TLC found two such points
before the first commit at an interval of 120 s, and none at 60 s or 75 s (wait
45 s, two changes). So with `commit=300` or `commit=600`, changes that are
minutes apart can cost a spin-up each. I did not measure it on a disk, and
changed no code: row F3260 has it.

### To run a proof again

Put the model and its proof module in one directory, and give the model its
types. Each `CONSTANT` and `VARIABLE` takes `\* @type: T;` on the line above
it, and so does each operator with an argument that is a record. The types are
those of `TypeOK`; the two records that need a name are:

```tla
\* @typeAlias: dbs = {valid: Bool, at: Int, hold: Bool, dirty: Bool,
\*                    owed: Bool, version: Int};
\* @typeAlias: c = {age: Int, st: Str, for: Int};
```

Then:

```sh
apalache-mc check --cinit=CInit --init=Init --inv=Ind --length=0 M.tla
apalache-mc check --cinit=CInit --init=IndInit --inv=Ind --length=1 M.tla
```

`--cinit=CNoCommit`, `CNoShort` and `CNoLong` leave out one condition of the
timer's proof each, and must fail.

## (c) The speed

| Check | TLC | Apalache |
|---|---|---|
| `MC_full_cache`, every state (depth 35) | 26 s | cannot |
| the same to depth 6 | not run | 4 s |
| to depth 10 | not run | 13 s |
| to depth 14 | not run | 116 s |
| to depth 18 | not run | stopped at 900 s |
| the ten `known_bugs/full_cache_*`, each | 0.9 to 3.1 s | 7 to 114 s |
| `MC_ident` to depth 3 | not run | out of its 7 GB after 605 s |
| `dcfs.tla`, one name, requests only, every state (depth 15) | 1 s | depth 5 in 258 s, depth 6 not done after 11 min |

- TLC visits every state in less time than Apalache needs for depth 14.
- The known bugs ran two at a time for Apalache, which slows it a little, and
  it stopped at the first invariant to fail, which is not always the one that
  the configuration names.
- `MC_ident` ran out of memory while Apalache translated the model: it had
  checked no state after the first.
- The `dcfs.tla` run has a lookup and a create on one name. With the steps for
  a stop and a restart, Apalache refuses the model ("Missing assignments"), and
  I did not find out why. TLC takes 1 s with them too.

Apalache's cost grows with the depth and with the size of the formula for one
step. Ours are large steps over records and sets, and few states, which is
what TLC is good at.
