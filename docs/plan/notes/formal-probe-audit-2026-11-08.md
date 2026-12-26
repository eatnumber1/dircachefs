# D2 (24.10): first audit of the probes in `formal/`

Gray, 2026-11-08. Reading only: no model or code is changed yet, and no TLC
run backs a claim below. It states what the audit has to settle before the
counterexample is built.

## What a probe is in the model

A probe reads the backing object under a name into `rdObj` (or a whole
listing into `rdList`) and a later step records it. The read sites:

| Model step | File | Code | Reads |
|---|---|---|---|
| `RNProbe` | `formal/dcfs_base.tla` | `ResolveName` / `ProbeChild` | `bCur.names[lk]` into `rdObj` |
| `PDRead` | `formal/dcfs_base.tla` | `PopulateDirectory` | `bCur.names[x]` for every `x`, into `rdList` |
| `CProbe` | `formal/dcfs_ns_mutations.tla` | `RecordNewChild` | `bCur.names[n]` into `rdObj` |
| `FCProbe` | `formal/dcfs_borndirty.tla` | `RecordNewChild`'s snapshot and probe of F | `bCur.f` into `rdVer`; no name, no `rdObj`, no absent outcome |
| `FLookupFrom` | `formal/dcfs_borndirty.tla` | `ResolveName` of F's name | `bCur.fn` into `rdLink` and `bCur.f` into `rdVer`; `FLCommit` commits `fDent = "absent"` when `~r.rdLink`, so an error there would be taken for absence |
| `ProbesDone` | `formal/dcfs_steps.tla` | `backing::Startup`'s probe (`ProbeRecoveredRows`) | `bCur.fn`; its comment says the probe's failure is not modelled for D |
| `ProbeRow` | `formal/lifetime.tla` | `ProbeRecoveredRows`, one row by handle | `bState[obj[i]] = "dead"`: two outcomes only, a real D2 site |
| `Start` | `formal/ident.tla` | `ProbeRecoveredRows` (`OpenNode`) | the handle probe, `Resolve`: answers an object, `Estale` or `Eio` (transient during an outage); `Start` drops a dirty row only if `Confirmed(r)`, so an error keeps it (`BugForgetOnError`, `BugUnconfirmedEstale` are the bugs) |

(`CSys` in `formal/dcfs_ns_mutations.tla` reads `bCur.names[n]` as the
mutation's own syscall, as do `bCur.names[r.n]` and `bCur.names[r.m]` in the
rename steps of the same file: not probes.)

## Finding 1: the model has no error outcome

Every name read above answers `NoObj` (absent) or an object; the file reads
(`FCProbe`, `FLookupFrom`, `ProbesDone`, `ProbeRow`) answer a flag or a
version, and none has an error outcome either. `formal/ident.tla` is the
exception: its `Resolve` already answers `Eio`, and `Start` keeps a row on it.
A probe whose syscall fails with an error that says nothing about the name
(`EIO`, `EACCES`, `ENOMEM`, any errno but `ENOENT`) is not a step of the model
at all, so the model cannot conflate it with absence, and also cannot show
that dcfs does not. `RNCommit` installs `Absent` exactly when `o = NoObj`
(`formal/dcfs_base.tla`, `RNCommit`), `CRec` replies `ENOENT` the same way
(`formal/dcfs_ns_mutations.tla`, `CRec`).

## Finding 2: the code, by reading, already keeps them apart

`ProbeChild` (`dcfs/backing.cc`) turns only `ENOENT` of the `openat`
into absence; any other error is returned and nothing is recorded. The same
holds in `RecordNewChild` (`dcfs/backing.cc`, `RecordNewChild`: an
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
- `ProbesDone` (`formal/dcfs_steps.tla`) and `ProbeRow`
  (`formal/lifetime.tla`), the probes of a recovered row
  (`formal/ident.tla`'s `Start` already has the error outcome): whether a
  failed probe there must keep the row dirty. By reading,
  `ProbeRecoveredRows` keeps it; unchecked.
- `FLookupFrom` and `FCProbe` (`formal/dcfs_borndirty.tla`): the file's probe
  has no name read, so its error outcome is a different shape from
  `RNProbe`'s; `FLCommit` is the commit that would take it for absence.

## What the first model step leaves (branch step-D2)

The first model step makes one probe fail: `RNProbe`'s, for a plain lookup
(`RNProbeFails`, with the known bug `probe_error_as_absent` and the
configuration `MC_probe_fail.cfg`). Still to do for 24.10's "every probe":

- the unlink's and the rename's lookups, which run the same `ResolveName`
  (slice D2b);
- `PDRead`'s probe of each child (D2c);
- the create's probe, `CProbe` / `RecordNewChild`, and `FLookupFrom` /
  `FCProbe`;
- the probes of a recovered row (D2d);
- `Trace.tla`: `RNProbeFails` has no trace action, and `ErrnoClass` still
  puts EIO in "other", so the recorder cuts a trace with an EIO.
