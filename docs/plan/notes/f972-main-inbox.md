# F972: Main's inbox delivers unprompted

Main 516 gave F972 to Erlang. Main 531 put it next after F971: "three of
your messages to Main were lost yesterday". A foreman's message to Main
reaches Main's session only when Main reads the sender's turn log, because
`tools/agents/tell.py` refuses "Main" ("no foreman named 'Main'"). F971's
idle-pool event adds a second sender: the deferred sweep's line for work
with no owner goes only to the sweep's stderr (Main 526, cited by Main as
Main 521), and F972's done condition sends it to Main's inbox.

## What already works

`tools/agents/wake_orchestrator.py` already delivers into Main's session.
It reads the switch file `~/.config/dcfs/orchestrator`, which on this
machine names the route `claude-code Dircachefs Main`. A headless
`claude -p --model haiku` sends the message with SendMessage. Its log,
`~/.cache/dcfs/wake-orchestrator.log`, shows deliveries to Main ending
`ok` (deferred-launch cancellations, 2026-11-14). Two gaps remain:

1. No foreman command reaches that route. A foreman's turn runs with
   `DCFS_DISPATCHER` set to its own session, so a bare
   `wake_orchestrator.py` from a foreman would wake the foreman itself.
2. The switch route keeps nothing on failure ("The orchestrator switch
   keeps nothing: cron mails its failure", in its docstring). Cron no
   longer wakes coordinators (F957), so a failed message is lost.

## Design

Main's inbox works as a foreman's does (`tools/agents/README.md`, "Foreman
sessions"): a call queues the message and returns, and a detached drainer
does the sending (Main 657: "do as foremen's inboxes already do"). No sender
waits on the send, so no sender needs a bound on it (russ, 2026-11-18: "Why
do we have a timeout at all?", then "timers are banned remember?"; Main 658).

- The inbox is `main.inbox/` beside the wake log, `~/.cache/dcfs`, with the
  counter `main.seq` and the drainer's lock `main.lock`. A message is one
  file, written unnamed and linked in under the next counter value, so the
  link is the delivery to the inbox and the names sort in the order queued.
  The writer, the lock and the listing are the foremen's, moved from
  `tools/agents/foreman_session.py` into `tools/agents/inbox.py` so both use
  one copy. The inbox replaces the switch route's
  `pending/orchestrator.jsonl`.
- `tell.py Main MESSAGE` queues the message, prefixed with the sender's name
  from the efforts roster (`Erlang (foreman-20) to Main: ...`), so Main knows
  who is asking without reading a turn log. It then starts Main's drainer if
  no drainer holds the lock, detached (its own session, never waited on,
  its output in `main.drain.log` beside `main.inbox/`, as a foreman
  drainer's is in `STATE.drain.log`), and exits. Exit 0 means queued;
  non-zero means the message could not be queued.
  `wake_orchestrator.py MESSAGE` on the switch route does the same without
  the prefix, so a run's end to Main is queued too.
- The drainer, `wake_orchestrator.py --drain-fd FD`, holds the lock it was
  started with. It sends every queued message, oldest first, as one batch
  through the switch file's route, and deletes them only after the route
  succeeds. On a failure it leaves them, logs it, releases the lock and
  exits, and the sweep retries. After an empty listing it releases the lock
  and lists the inbox once more, as a foreman's drainer does (the race with
  a new message): a message queued after its last listing, whose sender
  found the lock held, makes it take the lock again. The send has no bound:
  the drainer waits on its own child, which signals its exit. A send that
  never ends never blocks a sender, but its drainer holds the lock, so it
  holds Main's inbox: no later message is delivered until the drainer is
  killed. Killing it frees the flock (it goes with the drainer's open
  descriptor, man 2 flock), and the next sweep starts a new drainer
  (F1127 is to show such a drainer on the liveness panel). The
  drainer starts without the sender's own variables
  (`inbox.SENDER_ONLY`): it scans, and charges nothing to the sender's job,
  reservation or origins.
- The retry trigger is the sweep, settled by Main 657 ("do as foremen's
  inboxes already do"): `dashboard_lanes.py sweep-deferred`, which the
  refresh unit's ExecStartPost runs, runs `tell.py Main` without a message
  when Main's inbox has messages, and that call starts a drainer if none
  holds the lock, as a foreman's sweep does. It sends only messages already
  queued, never anything new, so it is not the polling wake F957 removed.
  Its start (`dashboard_lanes.py:start_sweep`) waits on systemd-run, which
  returns once the sweep's unit is queued, not on the send, with a bound of
  its own, `SYSTEMD_RUN_SECONDS` (F1128). A wait on a wake outside this
  change is `dashboard.py:WAKE_TIMEOUT` in `wake_for_followups` (F1129).
- The deferred sweep's line for a record with no owner is sent with
  `tell.py Main`, and to stderr as well only when it could not be queued
  (deferred_launch.py idle_pools). A record's notify command is started
  detached and not waited for, as a deferred run is started again.
- Delivery is at least once. A drainer that dies after the send and before
  it deletes the batch leaves it, and the next drainer sends it again; that
  is already the dispatcher routes' contract ("it can repeat and must not be
  lost").

## Model

The headless inbox model, `formal/foreman_inbox.tla`, covers a drainer that
runs turns under a session lock. Main's session runs its own turns, and the
drainer's send queues into it with SendMessage, so Main's drainer only
relays. A small model, `formal/main_inbox.tla`, has senders that queue and
return (or whose drainer does not start), one drainer under the lock whose
send can fail or never end and which can die at any step, a hung send
included (the drainer killed, the cancel path), the relist before the
drainer exits, and the sweep.
Its properties:

| Property | Says |
|---|---|
| `NoLoss` | every message queued is in the inbox or delivered |
| `PerSenderFifo` | one sender's messages reach Main in the order queued |
| `Delivered` | every message is delivered, when sends end (temporal) |
| `SendReturns` | a sender's call returns whatever the drainer does (temporal) |

The model grants one sweep per failed send and no more, so the relist, not
a sweep, must deliver what a drainer that ends well leaves behind. Its known
bugs: `waitOnWake`, a sender that waits for the drainer's send, fails
`SendReturns` when a send never ends; `noRelist`, a drainer that exits
without listing the inbox again, fails `Delivered`. The two bugs of the
version before keep their meaning in the drainer: `dropOnFail`, a drainer
that deletes the batch its send failed, fails `NoLoss`, and `noRetry`, no
sweep, fails `Delivered`.

## Out of scope

Brooks and other interactive foremen (F520 stage 2). The escalate-to-main
rule names SendMessage to "Dircachefs Main" as the way to reach Main.
Changing it to `tell.py Main` is a rule change, so it needs a rules seat in
review.
