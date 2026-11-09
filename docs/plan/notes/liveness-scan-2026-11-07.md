# Liveness scan: noticing as code (2026-11-07)

Main and russ, 2026-11-07: "I have to prompt you every few hours to fix it,
and it doesn't seem to stick. Fix it for good this time." Liveness kept
failing because an agent had to notice. This note defines the scan that
notices: state predicates over files and processes, run on events that
already happen, no timers.

## Inputs (all knowable, read once per scan)

- The foremen: every `~/.cache/dcfs/foreman-N.session.json` (STATE).
- Per STATE: `STATE.inbox/` (names matching 20 digits), `STATE.mark` (names a
  turn is reading), `STATE.turns.jsonl` (the CLI's output), `STATE.drain.log`,
  and `mode` in STATE (`"interactive"` or not), and `STATE.deferred` (a
  coordinator whose admission was refused; present or not).
- The process table, from `/proc` (pid, ppid, start ticks, argv), passed in as
  data so a test supplies a fixture.
- `/proc/locks`, as data: each flock with its holder pid and the pids blocked
  on the same lock (a line with `->`).
- Main's `tools/agents/foreman_session.py` and the modules it imports: path
  and mtime.

Unread messages of a foreman = names in `STATE.inbox/` minus names in
`STATE.mark`.

## Predicates (a finding is one foreman and one predicate)

- P1 held: a drainer of the foreman is alive; the last JSON event of
  `turns.jsonl` is a `result`; the CLI (a direct child of the drainer) is
  alive and has NO live descendant (a tool call: a bazel_gate run, a
  build, a sleep); and the foreman has unread messages, none newer than the
  last result (a broadcast reaches foremen one by one). Remedy: SIGTERM the
  CLI seen. Just before, the scan re-reads the foreman (still a result at
  the same byte, messages still unread), opens a pidfd of the pid, and
  re-reads the process table: the same pid must have the same start time,
  argv and parent and still no child. The signal goes through the pidfd, so
  the pid cannot be reused between the check and the kill. SIGTERM is never
  escalated, and a process of another user fails with EPERM, which is logged.
  Owner: Corbato.
  Main, 2026-11-07: Hopper, Erlang and Knuth looked held but were waiting on
  gate runs; a CLI with a live descendant is not idle.
- P2 stale: a turn has ended with a `result` since the mtime of main's
  `foreman_session.py` or a module it imports, and the drainer still runs
  other code. A drainer reloads from main before each batch of turns, so
  one that began before main changed heals at its next batch; while a turn
  runs, `turns.jsonl` is written as it goes, so its mtime says nothing and
  only a last event `result` ends a turn. Other code is a
  `foreman_session.py` from a path other than main's, or, for a lone
  drainer, an identity in its drain log (the last `foreman_session: code:`
  line, logged afresh by a reload, which keeps the start time) other than
  main's `code_identity`; with several drainers (the log holds the newest
  one's identity) or none logged, a start before main's files. Report only,
  once per set of drainer pids. Owner: Corbato.
- P3 undelivered: unread messages, `mode` not interactive, no live drainer,
  and no `STATE.deferred` whose oldest unread message is younger than 30
  minutes (a deferred coordinator waits for admission, a stated reason;
  every refusal rewrites `STATE.deferred`, so the age is the oldest unread
  message's). An older deferral is P3, once per oldest unread (its name is
  in the fingerprint), because nobody else sees a coordinator never admitted
  until F750.
  Report only. Owner: Corbato.
- P4 denied: the last line of `STATE.drain.log` is a hard
  `permission denied: ...` line and `turns.jsonl` is not newer than the log.
  Report only. Owner: the foreman itself.
- P5 unread-interactive: unread messages and `mode` interactive. Report only.
  Owner: whoever sits in that session (Brooks; russ).
- P7 claimed-run: the last result of the turn says a run is in flight
  ("in flight", "in the background", "wake me"), and no child of the CLI and
  no process other than a CLI or drainer has its real cwd in the foreman's
  lane, and no message waits. Nothing
  then delivers the run's end to the foreman (Main, 2026-11-07, after this
  foreman's own stall). Report only. Owner: the foreman itself.
- P6 gate-wait: a live descendant of the foreman's CLI is blocked on a gate
  lock (`/proc/locks`). A wait on a holder that runs is the gate working
  (Main, 2026-11-07, after P6 flooded Lamport). It is a stall only when the
  chain of waits (the holder waits for another lock, whose holder waits...)
  ends in a holder that is gone, or comes back to a waiter (a cycle).
  Evidence: the lock's holder pid with the foreman it belongs to and its
  argv, and where the chain ends. Report only. Owner: the foreman that
  holds the lock, else Lamport.

## Events and dedup (no timers)

The scan runs after every `foreman_session.py` send and at every turn end,
over all foremen. A scan started by the scan's own send is suppressed with
`DCFS_LIVENESS_SCAN=1` in the environment of that send.

A finding is *confirmed* at its second consecutive sighting with the same
fingerprint (predicate, foreman, the evidence: the result's byte offset, pids;
never the full unread list, which grows with the report). A transient state (a
message about to be streamed in) vanishes before the second sighting, so it is
never reported and the P1 remedy never fires on it. The ledger
(`~/.cache/dcfs/liveness_scan.json`, under flock) holds, per (foreman,
predicate): the fingerprint last seen and its sighting count, and the
fingerprint last reported. A confirmed finding is reported to its owner's
inbox once per fingerprint; a scan that no longer sees the predicate clears
the entry, so the next occurrence is new. The remedy of P1 is applied once per
fingerprint too. Every report and remedy is appended to
`~/.cache/dcfs/liveness_scan.log`.

No finding's fingerprint carries the full unread list (P1, P3 and P5: it
grows with every report, so each report would be a new finding); the one
exception is a deferred P3, which carries the oldest unread's name. A
finding goes to its owner when the owner has a session here, else to
Lamport; P1 and P3 about the owner's own inbox go to Lamport, never into
that inbox. When Lamport himself is the stuck foreman and Corbato has no
session, the one report goes into Lamport's own inbox: the fingerprint is
stable, so it is one message, not a loop.

Model: `formal/liveness_scan.tla` (concurrent scans under the ledger lock;
at most one report per fingerprint episode; remedy only after a second
sighting; a cleared state restarts the episode).

Lamport's two-hourly cron covers total silence (no event at all).
