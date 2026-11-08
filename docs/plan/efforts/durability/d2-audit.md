# D2 (24.10): first audit of the probes in `formal/`

Gray, 2026-11-08. Reading only: no model or code is changed yet, and no TLC
run backs a claim below. It states what the audit has to settle before the
counterexample is built.

## What a probe is in the model

A probe reads the backing object under a name into `rdObj` (or a whole
listing into `rdList`) and a later step records it. The read sites:

| Model step | File | Code | Reads |
|---|---|---|---|
| `RNProbe` | `formal/dcfs_base.tla` | `ResolveName` / `ProbeChild` | `bCur.names[lk]` |
| `PDRead` | `formal/dcfs_base.tla` | `PopulateDirectory` | `bCur.names[x]` for every `x` |
| `CProbe` | `formal/dcfs_ns_mutations.tla` | `RecordNewChild` | `bCur.names[n]` |
| `FCProbe` | `formal/dcfs_borndirty.tla` | the born-dirty probe | `bCur.names[...]` |
| `dcfs_sync.tla:134` | `formal/dcfs_sync.tla` | the sync point's probe of a recovered row | `bCur.names[n]` |

(`dcfs_ns_mutations.tla:273-274` and `:170` read `bCur.names` in the
mutation steps themselves, not in a probe.)

## Finding 1: the model has no error outcome

Every read above answers `NoObj` (absent) or an object. A probe whose syscall
fails with an error that says nothing about the name (`EIO`, `EACCES`,
`ENOMEM`, any errno but `ENOENT`) is not a step of the model at all, so the
model cannot conflate it with absence, and also cannot show that dcfs does
not. `RNCommit` installs `Absent` exactly when `o = NoObj`
(`formal/dcfs_base.tla:757-764`, `RNCommit`), `CRec` replies `ENOENT` the same way
(`formal/dcfs_ns_mutations.tla:51-60`, `CRec`).

## Finding 2: the code, by reading, already keeps them apart

`ProbeChild` (`dcfs/backing.cc:649-677`) turns only `ENOENT` of the `openat`
into absence; any other error is returned and nothing is recorded. The same
holds in `RecordNewChild` (`dcfs/backing.cc:1998-2003` at this tip: an
`ENOENT` is reported to the model as absent, the status is returned in both
cases, and nothing is recorded). So the expected result is that the code is
right and the model is silent, not that the code is wrong. That has to be
shown by a deterministic fault test per site, not by this reading.

## What D2 has to do, in the plan's order

1. A model counterexample: add an error outcome to the probe steps as a
   known-bug variant under `formal/known_bugs/` (as `reply_unknown_as_negative`
   does), in which the error is taken for absence, and let TLC find the
   violation (a served or recorded absence for an object that exists).
2. Fix the model: the error outcome is a distinct third result, and a step
   that takes it records nothing, clears no unknown state and replies the
   error. Add it to the configs.
3. Check the code at each site in the table with a fault test that makes the
   probe fail with a non-`ENOENT` error (the `--wrap` machinery) and checks
   that the name stays unknown. A site with no such test gets one first.
4. Coordinate 25.143's predicate audit (F80), which owns the matcher side.

## Open questions for the maintainer or the protocol reviewer

- Does the model's `rdList` (a whole listing) need a partial-failure
  outcome: `getdents64` fails halfway, so some names were read and the rest
  are unknown? The code returns the error before phase B; the model would
  have to say that the read names are not recorded either.
- `FCProbe` and the sync point's probe of a recovered row: whether a failed
  probe there must keep the row dirty. By reading, `ProbeRecoveredRows` keeps
  it; unchecked.
