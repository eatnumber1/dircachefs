<!-- SPDX-License-Identifier: MIT -->
# F1078: what follows a background task's end

`captures/idle_order.txt` counts, for each time a stream's background task
list went empty after a `result` (the CLI idle) with a task's end announced
since, what came next. The input is every coordinator's
`foreman-*.session.json.turns.jsonl` under `~/.cache/dcfs/` (the CLI's
stream-json events, plus the drainer's `dcfs_turn` start and end lines).
The command is the header of the capture (a `jq` and `gawk` pipeline); the
CLI versions are in `captures/idle_versions.txt` (2.1.309 to 2.1.325).

An end is announced by a `task_updated` event whose patch has the status
`completed`, `failed`, `killed` or `stopped`, or by a `task_notification`.
The columns of the capture are the end statuses seen since the result and
what came next, within seven events:

- `init, then the CLI own turn`: an `init` event, the start of a turn, with
  no replay of a user message after it: the CLI started the turn itself,
  from the task's notification.
- `init, then a replayed message`: an `init` followed by a user event that
  has `isReplay` set. The CLI echoes a message that arrived on its stdin
  with `--replay-user-messages`, so this turn was started by a batch the
  drainer streamed, not by the notification.
- `the CLI exited (dcfs_turn end), no turn`: the drainer's own record that
  the CLI's process ended came next.
- `next event D start`: the drainer began a new turn (`dcfs_turn` start).

Counts of 2,408 ends: a turn followed in 2,314 (the CLI's own in 2,240, a
streamed batch's in 74), the CLI exited in 93, and in one the drainer began
a new turn. Before the `dcfs_turn` lines were read the exits were counted
as the turn that the next run began, and the capture showed 2 with no turn.

The exits are the CLI's own ceiling for a task it waits on. Each log of
`captures/idle_no_turn.txt` (the last lines of two coordinators' logs) ends
with the stream's `task_notification` with status `stopped`, the empty
list, the drainer's `dcfs_turn` end line (return code 0) and the CLI's
message "Background tasks still running 10m after the last turn (...);
stopping them. Set CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS=0 to wait
indefinitely." That message appears 21 times in those two logs; I did not
check that all 93 exits had it.

On the path where no turn follows, `LiveFeed.tasks_changed` does not end
stdin, since an end was announced (`ended`); the CLI exits by itself and
the drainer sees its output close, so nothing waits on stdin. A task that
ends with no turn after it, on a CLI that stays up, would leave stdin open:
the stated limit of `formal/README-foreman-inbox.md`, "A CLI that is never
ended". No recorded case of it exists.
