# Flight recorder: a killed run's file lacks its last events

(Evidence, 2026-11-06.)

Owner: foreman-10 (Floyd). Status: decided (Main chose option (a)) and the
rest explained: see "Outcome" and "Cause of the remaining misses".

## What was tested

`//test/qemu:flight_recorder_kill_test` (branch `f10-s12e`): a guest child
takes the name `dcfs-hung` and blocks in a read; the test waits until
`/proc/PID/stat` says `S`, until the instance's `per_cpu/cpu0/stats` says
`entries: 0`, then prints the `--kill-on` word; the host kills QEMU; the host
check (`CheckKilledStream`) wants the child's `sched_switch` in the cut file.
Run with `--runs_per_test=30` on the `fast` config (30 guests at once), and
alone (about 1 failure in 10).

## Where the events are lost: numbers

Guest recorder's own count of what it wrote to `/dev/hvc0`
(`/run/flight_recorder.diag`, updated after each batch) against the host file
at the kill, `buffer_percent` 0, failing runs:

| guest wire bytes | host file bytes | host events decoded |
|---|---|---|
| 932516 | 942820 | 561 (cut by the kill) |
| 1170780 | 1179036 | 740 |

The host file is always at least the guest's last count (the guest count is
taken at the end of the last batch) and every frame decodes. Nothing is lost
after the recorder's write: not in hvc, not in QEMU's chardev, not in the host
decoder. The file's last events are boot-time `rcu_preempt`, `kworker` and
`migration` switches; none is of the test binary or `dcfs-hung`, while the
ring still held `entries: 1` to `5` at the kill. A wait of 0.5 s or 3 s after
`entries: 0`, and a `tcdrain` of the port after every batch, changed nothing.
`per_cpu/cpu0/buffer_percent` does not exist in the pinned 6.18.59 (the
top-level file is the only one).

## Two regimes of `buffer_percent`

- **0** (what the recorder sets): the recorder wakes on almost every event
  and the stream floods: 227 to 1000 frames, each a 4 KiB page holding about
  1.5 events (1 to 4 MB in a few seconds). The newest events still sit unread
  when the guest goes quiet; 6 to 14 of 30 runs lacked the hung task's switch.
  Before the filter excluded `khvcd` (the console driver thread, whose own
  switches the port traffic fed back) the flood was worse.
- **1**: the stream shrinks 5 to 10 times (35 to 105 frames). The failures
  change kind: the ring never reaches the watermark and the test's wait for
  `entries: 0` times out (3 of 30). Events under the watermark wait
  indefinitely.

## Conclusion

A wake-only recorder (no timeout) holds a killed run's events only up to the
last wake. The normal stop flushes the rest, so every normal-end test passes.

## Options

(a) Keep wake-only; S1.2e promises "up to the last wake" for a killed run and
adds a flush hook: SIGUSR1 makes the recorder drain its pages and its port and
acknowledge; the kill test calls it before the kill marker (and init's
watchdog path can too). No timeout, no sleep.
(b) A poll timeout (100 ms) in the recorder: bounded loss, but breaks the
no-timeout rule; needs russ.

Floyd recommends (a).

## Outcome (2026-11-06)

Main chose (a). `flight_recorder flush` (SIGUSR1 to the recorder, which drains
its pages and its port and answers with SIGUSR2) is called by the kill test
before the kill marker. Without the call 3 of 30 runs lacked the event; with
two flushes 3 of 100; with five flushes 0 of 100. The guest `init` has no
watchdog of its own (the host kills QEMU at the time limit), so there is no
init path to call it from.

## Cause of the remaining misses (2026-11-07)

The misses that five flushes left (2 to 6 runs in 100) were not a loss in the
recorder, the port or QEMU: the ring was empty after every flush and the host
decoded as many events as the guest had read. The recorder's own filter
dropped the event. It excluded every switch whose next task was `khvcd` (to
break the recorder-to-`khvcd` feedback), and the hung child's block is such a
switch whenever `khvcd` runs next, which depends on scheduling and host load.
The filter now keeps a switch to `khvcd` only from the kill test's named child
(`FlightSchedSwitchFilter`, test/qemu/guest/flight_recorder.h); the host test
test/qemu/flight_filter_test.cc pins it. The cause is from the filter's text
and the kernel's commit-time discard of an event that fails its filter, as
a model read it in the v6.18.59 source (not re-read here); the kill test has
one passing run on the fix and no rate is claimed. The host test of the
killed check (test/qemu/flight_check_binaries_test.cc) covers only the refuse
case; the accept case is the guest kill test.

Why the host test evaluates the filter's text and does not ask the kernel:
the host cannot ask the kernel which events a filter admits, and a guest
test cannot make `khvcd` the next task deterministically (the scheduler picks
it). The evaluator (test/qemu/flight_filter_eval.h) pins the text of the
filter; the kernel's side is covered by the guest tests, in which a filter
that does not parse (EINVAL) fails the recorder.

## The second miss (2026-11-07): the switch to the recorder

The kill test failed once more on the khvcd fix (1.0 s, "no event of
dcfs-hung", the stream decoded with its setup record and no stats record; the
lines are in .review/s12e-research/kill-fail-serial.txt). From the test and
the filter, not from a trace (that run printed no ring counters):

- The ring cannot have been empty because the child's switch was not yet made.
  The guest has one vCPU (qemu_cc_test.bzl, `cpus = 1`), the child renames
  itself before it writes its byte, and the parent reads that byte only after
  the child has left the CPU. So a switch with prev_comm dcfs-hung was made.
- That switch was dropped by the filter: if the recorder was runnable (the
  events before it had woken it, buffer_percent being 0), the scheduler may
  run it next, and `next_pid != <recorder>` drops that switch. The cause is
  the filter's text; that the recorder was the next task in the failing run
  is inferred from it, not seen.
- The stats record is written only when the recorder stops (SIGTERM), so a
  killed run never has one: its absence says nothing.

The fix lets the hung task's switch through whatever runs next
(`prev_comm == "dcfs-hung"` first, in the filter): the child blocks once, so
no loop reopens. The red test is KeepsTheHungTasksSwitchToTheRecorder.
