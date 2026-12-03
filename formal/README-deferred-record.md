# A deferred launch's record: the job starts once

`deferred_record.tla` (F1305) checks one record of
`tools/agents/deferred_launch.py`: a launch a full pool deferred, kept as
one file until a run of it passes its capacity checks. The job the record
stands for starts at most once.

## Who touches the record

- A sweep (`deferred_launch.sweep`) loads the records and, for the one it
  tries, writes a claim into it (`_try`: `tried_at`) and starts a run of
  it, `foreman.py --deferred-id ID`.
- A run that passes every check removes the record
  (`deferred_launch.remove`) and then starts the job. A run that finds the
  record gone is refused as cancelled and starts nothing.
- A run that is refused for capacity rewrites the record's reason
  (`deferred_launch.update_reason`), which clears the claim.
- Four removals start nothing, and the model's `Cancel` stands for all
  of them: `deferred_launch.py cancel ID`; the sweep's end of a record
  whose entry is on no chain any more (`sweep`, "ended"); `_try`'s, when
  the run cannot be started (`OSError`); and `foreman.py`'s
  `drop_deferred_record`, when a run is refused for good or crashes in a
  way foreman catches.

The claim keeps a later sweep off the record for `CLAIM_SECONDS`. A run's
wait for admission has no bound (F1305: a call into admission waits for
the ledger's lock), so the claim bounds nothing, and the model lets a
sweep start a run of the record whenever the sweep holds a copy of it:
several runs of one record may be checking at once. Three runs are
enough for every variant: `"refusalWriteBack"` needs three (one that is
refused, one that starts the job, and the one the next sweep starts),
and `"sweepWriteBack"` needs two. Two are enough for the design as well:
in `"recheck"` no step makes the record exist once it does not, so only
the first removal finds it, whatever the number of runs.

## The variants

- `"recheck"` is the design. A write of the record, the sweep's claim or
  a refused run's reason, happens only while the record is still there,
  in one step with that check, and the sweep starts its run only when its
  claim was written. The code makes each of those one step, and the
  removal another, by the folder's lock (`deferred_launch.LOCK`, F1029):
  `sweep` holds it over its whole walk, from its load through its claims,
  `update_reason` over its load and its write, and `remove` over the
  removal. The lock spans the load, so in the code no removal comes
  between a load and the write that follows it, and the writes make no
  check of their own: every behaviour of the code is one of this
  variant's in which no removal comes between a write and the load
  before it, so each write finds the record there. The variant allows
  more, a removal between a load and its write, and the invariants hold
  there too. So the removal is the
  one step that decides: of the runs that pass, the first to remove the
  record starts the job, and no write brings the record back.
- `"sweepWriteBack"` writes the sweep's claim from the copy the sweep
  loaded, whatever became of the record. A run removes the record and
  starts the job between the sweep's load and its claim; the claim puts
  the record back and starts another run, which starts the job again
  (`known_bugs/deferred_record_sweep_write_back.cfg`).
- `"refusalWriteBack"` writes a refused run's reason from the copy it
  loaded. Another run removes the record and starts the job between that
  load and the write; the write puts the record back, and the next sweep
  starts a run that starts the job again
  (`known_bugs/deferred_record_refusal_write_back.cfg`).

## What the model leaves out

The record's contents: the model has only whether the file exists. Two
writes of one record that both find it there are ordered by the lock and
the later one stands, which changes when the record is next tried and
never whether the job starts. A run's checks are one step. A run that is
killed before it can act leaves the record as it is, as a run that never
takes its next step does; a run that crashes in a way foreman catches
removes the record (`drop_deferred_record`), which is the model's
`Cancel`. The waiting set's reservations, which a sweep also starts, are
admission's and have their own models.

The folder's lock serialises the code's sweeps. The model does not rely
on that: its one `sweep` variable stands for any number of sweeps at
once, serialised or not, since in `"recheck"` a claim depends only on
whether the record exists when it is written under the lock. A claim
that finds the record gone writes
nothing, starts no run and in the model changes only `sweep`; so sweeps
that load and then claim reach, on `file`, `pc` and `starts`, the states
of one sweep that loads again just before each claim that writes.

`SweepClaim` starts the run in the claim's step, while `_try` writes the
claim and then calls `start`, as two steps. The two differ by a stutter:
the run's next step needs the run to exist, and starting it touches
nothing the other steps read.

## Invariants

- `StartsOnce`: the job starts at most once.
- `StartedStaysGone`: once the job has started, the record does not
  exist again.
