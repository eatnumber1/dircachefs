# Withdrawing a join that gave no answer

`admission_join_withdraw.tla` (F1100) checks the cleanup of a join that
gave no answer. A `foreman.py` run that may wait asks admission once, by
joining the job to admission's waiting set as entry K, in one
transaction with the decision of the whole set
(`tools/agents/foreman.py:admission_join`): admitted, K is reserved with
the joining foreman as its holder; refused, K waits. When that
join gives no answer, its transaction may have committed or not, so the
ledger holds one of three states: no entry K, K waiting, or K reserved
with the joining foreman as its holder. Its launcher is told something,
and a launcher told
"refused" (exit 2) must never have K served, since it may launch the job
again.

## Other callers

While the joiner cleans up, other callers decide. Another join's walk may
reserve K for others: a reservation with no holder
(`tools/agents/admission_reservations.py:Ledger.unclaim`). The starter's
decide reserves K, or claims that reservation, for itself in its own
transaction (`admission.py`'s decide). The starter then reads the launch
object K's reservation keeps and starts the job from it
(`tools/agents/deferred_launch.py:_start_reserved`), and on an unwind it
reads the ledger again for which keys are turns'. Those reads change
nothing, and the model abstracts them: its starter starts the job from
its decision. After the start, K's reservation may go in three ways:

- a start that fails releases it, in one of two ways: the start-failed
  event, after which the starter tells the launcher and no record is
  left; or the run's own release when a later check refuses it on
  capacity (exit 4), after which the job waits as a deferred record;
- the holder's end releases it (`Ledger.release_dead`);
- it completes.

## The variants

`Variant` selects the cleanup. One entry and one starter are enough for
all of them.

- `"tombstone"` is the design. Each decision that reserves K marks it
  served in the same transaction (`Ledger.reserve`), and the mark outlives
  the reservation. One transaction (`admission.py cancel K`) removes K
  when it waits, or is reserved with no holder or with the joiner as
  holder, and the launcher is told "refused". It leaves a K another
  process holds, which that process starts, or a K the mark says was
  served, and the launcher is told K waits (exit 4). A withdraw that
  gives no answer may or may not have committed, and the launcher is told
  no answer (exit 3), which claims nothing either way.
- `"withdraw"` is the same withdraw with no mark: it finds a served K gone
  and tells "refused" (`known_bugs/admission_join_withdraw_no_mark.cfg`).
- `"releaseFirst"` releases K's reservation
  (`admission.py reservation-failed`, which fails it whoever holds it)
  and then cancels
  the waiting entry: the starter reserves K between the two.
- `"cancelFirst"` cancels and then releases: the starter reserves K before
  the cancel, which then misses it, and starts it after the release.

## What the model leaves out

The mark is kept past any withdraw: until the latest window end of K's
charges, and at least `EVENT_RETENTION` (seven days) after the decision,
while the withdraw follows the join's answer after only the wait of its
own `admission.py cancel` for the ledger's lock. That wait has no bound
(F1305), and the mark is assumed to outlast it. The case where it would
not, a holder of the ledger's lock that stays stuck for the seven days,
is the open item of `docs/plan/followups/F1305.tsv`. The model never
drops the mark. A starter that dies before it starts K loses it
as it loses any entry it reserved; `WF_vars(Start)` assumes it does not.

## Invariants

- `RefusedNeverServed`: a launcher told "refused" never has its job run.
- `RefusedWithdrawn`: a launcher told "refused" leaves K neither waiting
  nor reserved.
- `WaitingStarts`: a launcher told K waits has it started.
