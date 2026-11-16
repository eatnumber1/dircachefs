# F1000: turn logs read from saved offsets, outside the dashboard lock

The outage (Main 533-538): from about 01:50 PST on 2026-11-16, dashboard
refreshes held `~/.cache/dcfs-dashboard/lock` for 12 to 22 minutes each.
They were CPU-bound, with a coordinator's `turns.jsonl` open. Behind them
queued more refreshes, foremen's ledger add at run exit, lane-state,
`foreman.py --detach` and the deferred sweep.

## Where the time went

`admission.py measure`, which the refresh runs under the lock, read every
coordinator's turn log in full, twice: once in `turn_logs` and once in
`admission_funding.read_episodes`. On 2026-11-16 at 03:26 PST the logs
under `~/.cache/dcfs` totalled 754 MB. The largest were foreman-11 (114 MB),
foreman-20 (104 MB), foreman-26 (67 MB), foreman-5 (62 MB), foreman-13
(59 MB) and foreman-14 (55 MB). A profile of one measure, without Main's
transcripts, took 36.6 s on that host. Of that, 24.0 s were 790,144
`json.loads` calls, inside `read_episodes` (16.1 s) and `turn_logs`
(14.3 s). The outage's 12 to 22 minutes were that work on a loaded host
(Main 539: load 16 to 31 on 8 cores after the pause lifted; 15 to 20 when
read at 03:44 PST), with refreshes queued one after another.

## The fix

- `admission_funding.read_turn_log` reads one log from a saved offset and
  inode, as F978's `read_main` reads Main's transcripts. Its cache, one file
  per log in `turn_log_offsets/` beside the measurements, keeps only the
  fields the two readers use: a `dcfs_turn` stamp whole, a step or result
  with its stamp and tokens or usage, and the stamp of any other event. The
  text is dropped. Both readers take events from it. A last line not yet
  ended is read but not kept, as before.
- The dashboard refresh calls `admission.read_ahead` before it takes the
  lock. It reads what grew in every turn log and in Main's transcripts into
  the caches. The measure under the lock then reads only the few seconds of
  lines that grew since. Each cache file is replaced whole, so two
  refreshes reading at once each leave a consistent file.

Measured on the real logs (2026-11-16, 03:5x PST): the first read with an
empty cache took 17.4 s, and the next took 0.56 s for both readers together.
The result from the cache equalled a full read. The cache took 8.8 MB.

## A foreman run's refresh

`foreman.py` refreshes the dashboard at every run's end (since 25.94), so
the page and the cost measurements show the run before its launcher is
woken. A full refresh is what the run needs: its ledger row, its usage and
the measurements all feed the page and admission. What piled up was seven
refreshes waiting on the lock, each of which would collect the same state.
Coalescing them, so that at most one refresh waits and a run-end refresh
finding one waiting leaves it to that one, is the follow-up F1003 (one lock
per file, no slow work under any lock) can carry. With the read now under a
second, a refresh's lock hold is the other collectors' time.
