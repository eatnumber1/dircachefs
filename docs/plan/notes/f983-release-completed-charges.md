# F983: completed charges held the Claude week to its reset

Main 490, 491 (outage): from 04:44 PST on 2026-11-15 admission refused
every Claude turn, Main's subagents and every coordinator's own turns
included: "Claude week at 44.0% plus 49.03 reserved and 2.08 job points
exceeds its ceiling of 93.0%".

## Cause

Since F941, `admission_reservations.Ledger.reconcile` releases a
completed charge before its window ends only with measured coverage
(`measured_coverage`, F949). The Claude week has no measured lag, so
the charges of 38 completed jobs (49.03 points) were held to the
week's reset, Friday, while the meter already counted their spend.
Main released them by hand; the backup is
`~/.cache/dcfs/admission_reservations.json.bak-2026-11-15-release`.

## Model

`formal/admission_reservation_release.tla` (README section "Release
after the lag") adds completed charges, meter readings that count a
turn's spend only after a lag, coordinators whose own turns go
through admission, paused coordinators, and the liveness property
`FitTurnAdmitted`. Tonight's rule (`known_bugs/admission_release_hold.cfg`)
and a quota hold for a paused coordinator's waiting turn
(`known_bugs/admission_release_paused_hold.cfg`) both violate it; the
lag release, with and without a paused coordinator, passes.

## Fix

Main 491 ruled that completed charges must never hold a pool to its
window end; the length of the lag is not ruled. `reconcile` falls back to
`UNMEASURED_COVERAGE` where no valid coverage entry names the pool: a
completed charge releases at a same-window reading an hour after
completion. The hour is an assumption awaiting Main's confirmation, not
a measurement (F949 measured the ChatGPT meter's lag at under a minute;
the dashboard reads about four times an hour). The Claude meters' lag is
not measured: the ledger's `completed_at` and the history's timestamped
readings bound it only to the reading interval, about 15 minutes, and
the meter counts every Claude session, interactive ones included, so a
step in it cannot be tied to one job's completion. A charge whose job
has not completed is still held to its reset.

Hamming's seat f983a asked that an invalid coverage entry hold its
charge to the reset, since it may cite a longer lag (the commits "F983:
admission: tests: an invalid coverage entry holds its charge" and "F983:
admission: only a pool with no coverage entry gets the hour"). The seat
f983b found that this cannot reach production: the dashboard drops an
invalid calibration (`admission._coverage`), and a file with no
calibration has no `coverage` key, which the hold rule read as invalid,
so every pool would have been held to its reset again. Main 491's rule
wins: every pool without a valid entry, an unreadable file included,
gets the hour ("F983: admission: no valid entry gets the hour; expiry
releases none"), so no production case takes the model's `hold` rule
for a completed charge.
The same seat found that the expiry passes before pricing, in `reserve`
and in `reservation-report` reconciled without the measurements, which
released at the hour a charge whose pool's measured lag is longer; they
now release nothing (`admission_reservations.NOT_READ`).

## Liveness scan (3a)

A deferred coordinator's P3 ("unread, no drainer") was reported once per
oldest unread after 30 minutes, but each sweep's try of the coordinator
started a drainer for a moment, which cleared the ledger entry, so the
next scans reported it again: 219 notices to Corbato in six hours
(archived in `~/.cache/dcfs/inbox-archive-2026-11-15/`). P3 now skips a
deferred coordinator at any age.

Left: a P3 of a coordinator that is not deferred is still re-sent when
its finding clears and recurs, since the dedup model
(`formal/liveness_scan.tla`) clears an entry on a scan that does not see
it. Changing that is a change to the model's contract.

## Paused coordinators (3b)

`admission_policy --queued-from-sessions` counts every session with a
non-empty inbox as queued work, so a waiting inbox turn holds quota.
Production has no marker for a paused coordinator (the session files
carry `mode` "interactive" only), so 3b waits on Main's definition. The
same reader counts every inbox entry, read ones included (it does not
subtract `.mark`).

## F1103: the Claude week's release lag (Main 666)

Asked (F1103): how soon after a Claude turn ends does the Claude week
meter show its spend? There is no number yet: no cheap method can
measure the lag, and the method that can would cost at least six points
of the week. The assumed hour stays an assumption.

What the meter can show (read 2026-11-19, 05:34 to 06:10 UTC). The
history and cost figures are re-derived by `captures/f1103-derivation.txt`
from the raw rows in `captures/f1103-claude-week-readings.tsv` and
`captures/f1103-claude-week-turns.tsv`; its output is
`captures/f1103-derived.txt`.

- Both readers give whole points. A haiku probe's `rate_limit_event`
  gave `seven_day` utilization 0.45
  (`captures/f1103-probe-rate-limit-event.txt`), and
  `tools/agents/claude_usage.py` gave "45% used" 36 seconds later
  (`captures/f1103-usage-panel.txt`). None of the 1687 history
  readings of this window is fractional.
- Neither reader reports a finer Claude window. The event's
  `unifiedWindows` held only `seven_day`, and the panel showed only
  "Current week (all models)".
- A turn spends far less than one point. Over the 2184 Claude-week
  `turn/cold` samples in the dashboard's `cost_measurements.json`, the
  median is 0.0201 points, p90 0.0691 and p99 0.632. Nine reach one
  point, all of them coordinator turns of more than half an hour whose
  spend is spread over that time.
- Other sessions move the same meter: 12% to 45% over the last 25.0
  hours, 1.32 points an hour. That is 39 steps, 36 rises and 3 falls,
  33 net: one net rise about every 45 minutes.

Why the cheap methods give no number. A lag delays every reader by the
same time, so readings alone cannot show it. A measurement needs a spend
at a known time that is big enough to pick out in the readings. A
typical turn is about a fiftieth of a step. Whether a step follows the
turn depends on where the counter stands within its point, not on the
lag. Readings at short intervals around turns that already happen,
haiku probes (this one cost 0.00012 USD) and logged `rate_limit_event`s
(the same counter at the same resolution) can each tie a step only to
the last 45 minutes or so of everyone's spend (one net rise), not to
one turn's completion.

The logged events the brief named (`~/.cache/dcfs/*.turns.jsonl`,
foreman's `worker.jsonl`) were not visible to this worker. Its sandbox
shows `~/.cache/dcfs/` with only `claude-usage.lock` and
`foreman-prompts/`: "No such file or directory" for both the turn logs
and `foreman-runs` (`captures/f1103-logs-unreadable.txt`). Their events
reach the dashboard's history anyway. `dashboard.rate_limit_candidates`
adds each session's last event to the readings, so the history's rows
include them, dated by when they were read.

So the history was checked around the turns that come nearest to a
step: the nine turns of a point or more, with their recorded ends
(`captures/f1103-derived.txt`, "turns of one point or more"). Two ended
inside a six-hour gap in the readings (2026-11-17 19:50 to 2026-11-18
01:46) and show nothing. Of the other seven, the first reading after
the end had stepped for two:

- the 3.355-point turn ended at 2026-11-15T07:01:40Z, and 37 became 38
  at the 07:01:58 reading, 18 seconds later;
- the 1.045-point turn ended at 2026-11-16T01:34:48Z, and 49 became 50
  at the 01:43:39 reading.

For the other five, the first reading after the end had not stepped.
Neither of the two steps can be tied to its turn's end. The 3.355-point
turn spent its points over 7158 seconds, about 0.03 points a minute, so
its last minute was about a thirtieth of a step. It also overlapped the
1.107-point turn that ended at 06:53:15. A step 18 seconds after the
end is as likely to be the counter crossing a point on everyone's spend
as that turn's last minute showing up. These are the observations, and
they give no number.

The history also holds 10 falls of one point inside the window, for
example 13, 12, 13 between 05:57:50 and 06:00:08 on 2026-11-18, and
27, 26, 27 for about five minutes from 16:22:06. Readers disagreed by a
point for up to about five minutes. These rows are dated by when foreman
or the dashboard read them (`dashboard.rate_limit_candidates`,
`quota.json`'s `read_at`), not by when the server answered, so they do
not bound the lag either.

The cheapest method that would give a number is a burst of our own
spend: at least two points within a minute or two, so the readings jump
by two or more at a time no background explains, with a probe every
15 seconds or so. The lag is the time from the burst's end to the jump,
within one probe interval. The fitted rate (4.22e-8 points a cached
read, the samples' `source`) puts a point at about 24 million cached
reads. The meter's weights for uncached input and output tokens are not
published, so the size of a burst is a guess. Three observations would
cost at least six points, about two cold-turn maxima. The brief ruled
that out, so it is Main's call. For that call: at 45%, with about 26
hours to the reset at 2026-11-20T08:00:00Z and 1.32 points an hour, the
week ends near 80%.

Best bound: none. The readings bound the lag neither above nor below.
At whole-point resolution, a reading hides up to a point of everyone's
spend, about 50 median turns, whatever the lag. One more finding
matters for Main 666: each completed reservation holds the cold-turn
maximum, 3.36 points (the largest sample), against a median spend of
0.02. The hour therefore holds about 170 times what a typical turn
spent.

## Captures

| File | What it shows |
|---|---|
| `captures/model-hold-counterexample.log` | TLC: the hold rule violates `FitTurnAdmitted` |
| `captures/model-paused_hold-counterexample.log` | TLC: a paused hold violates it |
| `captures/release-red.log` | the release test on main's code: refused |
| `captures/release-green.log` | the same on the fix: OK |
| `captures/invalid-coverage-red.log` | f983a's hold for an invalid entry, since reversed: 5 failures |
| `captures/invalid-coverage-green.log` | the same on the fix: OK |
| `captures/every-reconcile-red.log` | 7 failures: invalid or absent coverage held to the reset, and an expiry pass released a charge under a three-hour lag |
| `captures/every-reconcile-green.log` | the same on the fix: OK |
| `captures/deferred-notice-red.log` | the P3 tests on main's code: 2 failures |
| `captures/deferred-notice-green.log` | the same on the fix: 83 tests, OK |
| `captures/f1103-probe-rate-limit-event.txt` | F1103: a haiku probe's `rate_limit_event`, utilization 0.45 |
| `captures/f1103-usage-panel.txt` | F1103: the `/usage` panel 36 s later, 45% |
| `captures/f1103-claude-week-readings.tsv` | F1103: the window's raw Claude-week readings |
| `captures/f1103-claude-week-turns.tsv` | F1103: the raw Claude-week turn samples |
| `captures/f1103-derivation.txt` | F1103: the scripts that export the rows and derive the figures |
| `captures/f1103-derived.txt` | F1103: their output: resolution, steps, turn costs, turn ends |
| `captures/f1103-logs-unreadable.txt` | F1103: the turn logs, as this worker's sandbox shows them |
