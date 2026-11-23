<!-- SPDX-License-Identifier: MIT -->
# F1078: what follows a background task's end

`captures/idle_order.txt` counts every time a stream's background task list
went empty after a `result` (the CLI idle), by the end statuses announced
since that result and by what came next, within seven events. The input is
every coordinator's `foreman-*.session.json.turns.jsonl` under
`~/.cache/dcfs/` (the CLI's stream-json events, the drainer's `dcfs_turn`
start and end lines, and the CLI's stderr message about its 10-minute
ceiling). The command is the header of the capture (a `jq` and `gawk`
pipeline); the CLI versions are in `captures/idle_versions.txt` (2.1.309 to
2.1.325). The logs grow, so each run of the command counts a few more.

An end is announced by a `task_updated` event whose patch has the status
`completed`, `failed`, `killed` or `stopped`, or by a `task_notification`.
The rows of the capture:

- `init, then the CLI own turn`: an `init` event, the start of a turn, with
  no replay of a user message after it: the CLI started the turn itself,
  from the task's notification.
- `init, then a replayed message`: an `init` followed by a user event that
  has `isReplay` set. The CLI echoes a message that arrived on its stdin
  with `--replay-user-messages`, so a batch the drainer streamed started
  this turn, not the notification.
- `the CLI exited (dcfs_turn end), no turn`: the drainer's own record that
  the CLI's process ended came next.
- `next event D start`: the drainer began a new turn (`dcfs_turn` start).
- `ceiling message`: the CLI's message "Background tasks still running 10m
  after the last turn (...); stopping them. Set
  CLAUDE_CODE_PRINT_BG_WAIT_CEILING_MS=0 to wait indefinitely." was in the
  window.

Counts of the 2,412 ends of the last run: a turn followed in 2,317 (the
CLI's own in 2,244, a streamed batch's in 73); the CLI exited in 94 (92
with the ceiling message in the window, 2 without); in one the drainer
began a new turn. An empty list with no end announced since the result
(the model's `Wake`) came up in none of the 2,412: an announced end came
before every empty list. The capture does not count the order of the
notification and the list, so no order is claimed for them.

Every one of those ends was recorded under the old drainer, which ended the
CLI's stdin at a result unless a wakeup was held. The 94 exits therefore
show what a CLI does with its stdin already ended: it winds down after the
10-minute wait and exits. They say nothing about a CLI whose stdin stays
open, which is the case the limit in `formal/README-foreman-inbox.md`,
"A CLI that is never ended", is about.

`captures/idle_no_turn.txt` holds the last lines of two coordinators'
logs, each a CLI exit of that kind, and the number of ceiling messages in
each log, from `grep -c` (16 in `foreman-17`, 6 in `foreman-25`, 22 in
all).

## The run with stdin open

`captures/stdin_open_sleep840.txt`: the code of this branch (the new
drainer, which keeps stdin open while the stream lists a task), CLI 2.1.325,
a haiku coordinator told to run `sleep 840` in the background and end its
turn. The drainer's lines give the time: the turn began at 08:23:40 UTC and
ended at 08:37:44, 14 minutes 4 seconds later. The task was listed for the
whole time, so the CLI's stdin was open for 14 minutes, past the 10-minute
mark: the CLI neither stopped the task nor exited, and no ceiling message
was written. When the task completed, the stream gave `task_updated`
(`completed`), `task_notification`, the empty list, an `init` and a
`result`: the CLI started a turn of its own. That is one run of one end
that a turn followed. It does not show a task end with no turn after it.

`captures/stdin_open_failed.txt`: the same code and CLI, a background
`sleep 20 ; false`. The stream gave `background_tasks_changed` (the task),
`result`, `task_updated` (`failed`), `task_notification` (`failed`), the empty
list, an `init` and a `result`: a turn of the CLI's own followed a failed end
too, with stdin open.

Two ends with stdin open, `completed` and `failed`, were each followed by
a turn, and none ended without one: the stated limit stands, on evidence from
the new drainer, not only from the old one's recordings.

Not done: a task end with no turn after it, with stdin open, was not
provoked: both ends the runs produced were followed by a turn. A killed task
was tried and not run: the guard refused the `kill` of the task's process
(rule-kill-only-your-own), and refused the task's own `kill -9 $$` in the
coordinator's Bash. An empty list with no end announced was not provoked
either. An earlier try was refused by admission because its claim was
row-scoped: a drainer turn needs a claim of scope `coordinator`, which the
later runs carried and admission admitted.
