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
   longer wakes coordinators (F957), so a failed message is lost. The
   `DCFS_DISPATCHER` routes already keep a failed notice in `pending/`
   and send it first, in order, with the next one.

## Design

- `tell.py Main MESSAGE` runs `wake_orchestrator.py` with `DCFS_DISPATCHER`
  and `DCFS_DISPATCHER_STATE` removed from its environment, so the switch
  file names the route. The message is prefixed with the sender's name from
  the efforts roster (`Erlang (foreman-20) to Main: ...`), so Main knows who
  is asking without reading a turn log.
- The switch route keeps a failed message in `pending/` like the dispatcher
  routes do, under the same lock. Earlier kept messages go out first, in
  order. tell.py exits non-zero; it says the message was kept only when
  the wake exits 4 (the file was written), and otherwise that it may not
  have been, so the sender also puts it in its turn text. The claude-code
  send is bounded by 90 s (wake_orchestrator.py SEND_TIMEOUT, which is
  tell.py WAKE_TIMEOUT); a timeout keeps the batch. An opencode, claude or
  agy route runs the coordinator's whole turn and has no bound.
- The deferred sweep's line for a record with no owner goes through the same
  path, and to stderr as well when that delivery fails
  (deferred_launch.py idle_pools). After the sweep's timeout the wake can
  still deliver it, so it can reach both Main and stderr.
- Delivery is at least once. A wake that dies after SendMessage and before it
  clears `pending/` sends the message again; that is already the dispatcher
  routes' contract ("it can repeat and must not be lost").

## Model

The headless inbox model, `formal/foreman_inbox.tla`, covers a drainer that
runs turns under a session lock. Main's session runs its own turns, and
SendMessage queues into it, so Main needs no drainer and no lock on the
session. A small model, `formal/main_inbox.tla`, has senders, the pending
file under its lock, a wake that can fail or die between its send and its
clear, and one retry trigger. Its properties:

| Property | Says |
|---|---|
| `NoLoss` | every message sent is in `pending/` or delivered |
| `PerSenderFifo` | one sender's messages reach Main in the order sent |
| `Delivered` | every message is delivered (temporal, needs a retry) |

Its known bugs: `dropOnFail` (the switch route today) fails `NoLoss`, and
`noRetry` fails `Delivered`.

## For Main

The retry trigger needs a ruling. `Delivered` holds only if a kept message is
retried without a new message to carry it. Erlang's proposal: the deferred
sweep, which the refresh unit's ExecStartPost already runs, sends Main's
`pending/` when it is not empty. It wakes Main only with messages that were
already sent and failed, never with anything new, so it is not the polling
wake F957 removed. The alternative is that a kept message waits for the next
message to Main, which can take hours.

Out of scope: Brooks and other interactive foremen (F520 stage 2). The
escalate-to-main rule names SendMessage to "Dircachefs Main" as the way to
reach Main. Changing it to `tell.py Main` is a rule change, so it needs a
rules seat in review.
