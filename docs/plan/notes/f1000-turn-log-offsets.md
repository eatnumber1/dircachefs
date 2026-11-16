# F1000: turn logs read from saved offsets, outside the dashboard lock

The outage (Main 533-538): from about 01:50 PST on 2026-11-16, dashboard
refreshes held `~/.cache/dcfs-dashboard/lock` for 12 to 22 minutes each.
They were CPU-bound, with a coordinator's `turns.jsonl` open. Behind them
queued more refreshes, foremen's ledger add at run exit, lane-state,
`foreman.py --detach` and the deferred sweep.

## Where the time went

`admission.py measure`, which the refresh runs under the lock, read every
coordinator's turn log in full, twice: once in `turn_logs` and once in
`admission_funding.read_episodes`, each parsing every line as JSON. The
outage's 12 to 22 minutes were that work on a loaded host, with refreshes
queued one after another. Main reported (message 539, 2026-11-16) a load
of 16 to 31 on 8 cores after the pause lifted; no capture of it was kept.

## The fix

- `admission_funding.read_turn_log` reads one log from a saved offset and
  inode, as F978's `read_main` reads Main's transcripts. Its cache, one file
  per log in `turn_log_offsets/` beside the measurements, keeps only the
  fields the two readers use: a `dcfs_turn` stamp whole, a step or result
  with its stamp and tokens or usage, and the stamp of any other event. The
  text is dropped. Both readers take events from it. A last line not yet
  ended is read but not kept, as before. A log cut short while it is read
  ends the read at its new end (Hamming r1). Without that stop the read
  never ends, and the test that cuts the log runs into its timeout:
  `docs/plan/notes/f1000-turn-log-offsets/captures/r3-cut-mutation-red.log`.
- The dashboard refresh calls `admission.read_ahead` before it takes the
  lock. It reads what grew in every turn log and in Main's transcripts into
  the caches. The measure under the lock then reads only the few seconds of
  lines that grew since. Each cache file is replaced whole, so two
  refreshes reading at once each leave a consistent file. A test puts one
  of Main's transcripts beside a turn log and finds both caches written
  before the lock is taken; with the read of Main's transcripts taken out
  of `read_ahead`, it fails:
  `docs/plan/notes/f1000-turn-log-offsets/captures/r2-main-ahead-red.log`.

`measure_reads.py`, beside this note, runs both readers on the real logs:
in full, as the measure did before, then through an empty cache and a warm
one. Erlang (foreman-20) decided on 2026-11-16 that it stays a one-off
beside the note rather than a tool under `tools/agents/` with a Bazel
target: it measures this host's logs once, for this note, and nothing runs
it again; the readers it times are tested in `admission_test`'s
`TurnLogOffsetTest`. On 2026-11-16 at 04:52 PST:

```capture=docs/plan/notes/f1000-turn-log-offsets/captures/measure-reads.log
turn logs: 23, 763 MB
full read: 21.44 s
empty cache: 11.84 s
warm cache: 0.40 s
empty cache equals full read: True
warm cache equals full read: True
cache: 9.2 MB
```

The cache keeps every stamped event since each log began, so it grows with
the logs; trimming it to what the readers still need is left to F1003.

## A foreman run's refresh

`foreman.py` refreshes the dashboard at every run's end (since 25.94), so
the page and the cost measurements show the run before its launcher is
woken. A full refresh is what the run needs: its ledger row, its usage and
the measurements all feed the page and admission. What piled up was seven
refreshes waiting on the lock, each of which would collect the same state.
Coalescing them, so that at most one refresh waits and a run-end refresh
finding one waiting leaves it to that one, is left to F1003 (one lock per
file, no slow work under any lock). With the read now under a second, a
refresh's lock hold is the other collectors' time.
