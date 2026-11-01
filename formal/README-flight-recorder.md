# The flight-recorder model

The model is `flight_recorder.tla`. The design, the requirements (R1 to R5) and
the production path are in
[`docs/plan/notes/kernel-tracing-2026-10-31.md`](../docs/plan/notes/kernel-tracing-2026-10-31.md),
"Flight recorder design". The model was written for the note's review: the
Opus deciding review found that the first design, a guest process dumping a
buffer after the test, leaves nothing when the host kills the guest, which is
what F317 needed the recorder for.

## What it models

A guest emits trace events numbered by the counter clock, a ring stores them
(a full ring drops one, and the number stays missing), a reader moves them into
a console, and the host appends what arrives to a file. The host may end the
guest: a timeout ends a hung one, and with `KillAnytime` a power cut ends a
running one at any step; what the ring and the console held is lost. The host
then reads the file and gives a verdict on the trace: `complete`,
`incomplete`, or `noanswer` (the recorder's setup failed).

Not modelled: the test and its verdict (no variable here is read by the test:
the recorder cannot change it by construction, and the guest test of the code
checks it), the event kinds, and time. The host timeout is not time: without
`KillAnytime` it fires only when the pipeline has nothing to do, which states
that the timeout is long against the pipeline's latency; the cost is that the
model says nothing about a timeout that fires early, which is what
`KillAnytime` covers with the safety properties only.

## Properties

- `Conservation`: every emitted event is kept, in flight, dropped to overrun or
  lost to the end of the guest; none vanishes.
- `HostFileSound`: the kept stream is in order and holds only emitted ids.
- `CompleteMeansNoLoss` (R5): a `complete` trace has every emitted event.
- `NoTraceIsNoAnswer` (R5): a failed setup is `noanswer`, never "nothing found".
- `HungRunLeavesEmitted` (R2): a hung guest ended by a timeout that waited for
  the pipeline leaves every event it emitted and did not drop.
- `EveryRunEnds` and `HungDrains`: the intent liveness, under weak fairness of
  the reader, the delivery, the end of the guest and the host's verdict.

## Configurations and known bugs

`MC_flight_recorder.cfg` is the main one and the control of both known bugs.
`MC_flight_recorder_kill_anytime.cfg` lets the guest end at any step.

- `in_guest_dump`: the reader copies only when the guest is done.
  `HungRunLeavesEmitted` fails.
- `complete_with_loss`: the host trusts a gapless head and ignores the
  reader's count of dropped events. `CompleteMeansNoLoss` fails.

Four reach witnesses (`MC_flight_recorder_reach_*.cfg`) say a good outcome
never happens and TLC finds that it does (a complete trace, a no-answer setup,
events kept after a kill, a visible loss), so the controls do not pass for want
of a good path.

## Trace validation

None yet: no code emits the channel's events. S1 of the note builds the guest
reader and the host's keep or delete step; its trace spec comes with it, and
the gap line of `tools/repo_shape_models.txt` comes off then.
