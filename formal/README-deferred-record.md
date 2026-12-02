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
- `deferred_launch.py cancel ID` removes the record.

The claim keeps a later sweep off the record for `CLAIM_SECONDS`. A run's
wait for admission has no bound (F1305: a call into admission waits for
the ledger's lock), so the claim bounds nothing, and the model lets a
sweep start a run of the record whenever the sweep holds a copy of it:
several runs of one record may be checking at once. Three runs are
enough for every variant.

## The variants

- `"recheck"` is the design. A write of the record, the sweep's claim or
  a refused run's reason, happens only while the record is still there,
  in one step with that check, and the sweep starts its run only when its
  claim was written. The code makes each of those one step, and the
  removal another, by holding one lock on the records directory
  (`deferred_launch.locked`) across it. So the removal is the one step
  that decides: of the runs that pass, the first to remove the record
  starts the job, and no write brings the record back.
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
never whether the job starts. A run's checks are one step, and a run that
neither passes nor is refused (it dies) leaves the record as it is, as a
run that never takes its next step does. The waiting set's reservations,
which a sweep also starts, are admission's and have their own models.

## Invariants

- `StartsOnce`: the job starts at most once.
- `StartedStaysGone`: once the job has started, the record does not
  exist again.
