# The flight-recorder model

The model is `flight_recorder.tla`. The design, the requirements (R1 to R5) and
the production path are in
[`docs/plan/notes/kernel-tracing-2026-10-31.md`](../docs/plan/notes/kernel-tracing-2026-10-31.md),
"Flight recorder design". The model was written for that note's review: the
Opus deciding review found that the first design, a guest process dumping a
buffer after the test, leaves nothing when the host kills the guest, which is
what F317 needed the recorder for. A second Opus review of the model itself
(2026-11-01) made the host decide only from what it received, made an empty
trace no answer, let a hung guest keep emitting, and let the guest end after
the test.

Contents:

1. [What it models](#what-it-models)
2. [Properties](#properties)
3. [Configurations and known bugs](#configurations-and-known-bugs)
4. [What it does not cover](#what-it-does-not-cover)
5. [Trace validation](#trace-validation)

## What it models

A guest emits trace events numbered by the counter clock, a ring stores them
(a full ring drops the newest and the number stays missing), a reader moves
them into a console, and the host appends what arrives to a file. The reader's
first record says whether its setup worked; at a normal end it stops tracing,
drains the ring and sends a last record with the count of dropped events. The
host may end the guest: a timeout ends a hung one, and with `KillAnytime` a
power cut ends it at any step (in setup, running, hung or after the test); what
the ring and the console held is lost. The host then decides from what it
received: `complete` (the setup record, a non-empty gapless stream and a zero
count), `incomplete`, or `noanswer` (no setup record, a failed setup, an empty
stream). For R5 only `complete` is an answer: `incomplete` and `noanswer` both
say the trace cannot be relied on.

The host timeout is not time. Without `KillAnytime` it fires only when nothing
in the pipeline can move, which states that the timeout is long against the
pipeline's latency, for the events emitted before the hang (a hung guest keeps
emitting, so the property covers the events up to the hang). `ReaderMayStall`
is the hang that stalls the reader too: the timeout then loses events, visibly.

## Properties

- `Conservation`: every emitted event is kept, in flight, dropped to overrun or
  lost to the end of the guest; none vanishes.
- `HostFileSound`: the kept stream is in order and holds only emitted ids.
- `KeptIsPrefix` and `AppendOnly` (R2): with no overrun the kept stream is a
  prefix of what the guest wrote, and the file only grows by appending. The
  second one names the assumption that what QEMU wrote before the guest was
  ended stays on the host (unverified; S1's test kills a guest to check it).
- `CompleteMeansNoLoss`, `NoEmptyComplete` and `NoTraceIsNoAnswer` (R5): a
  `complete` trace has every emitted event and at least one; a recorder the
  host did not hear start is `noanswer`.
- `HungRunLeavesEmitted` (R2): a hung guest ended by a timeout that waited for
  the pipeline loses none of the events it emitted before the hang.
- `EveryRunEnds` and `HungDrains`: the intent liveness, under weak fairness of
  the reader, the delivery, the end of the guest and the host's verdict.

## Configurations and known bugs

`MC_flight_recorder.cfg` is the main one and the control of the known bugs.
`MC_flight_recorder_kill_anytime.cfg` lets the guest end at any step,
`MC_flight_recorder_reader_stall.cfg` lets a hang stall the reader, and
`MC_flight_recorder_larger.cfg` checks larger bounds with the power cut. The
state counts, from TLC: 300 distinct states (main), 576 (kill anytime), 256
(reader stall), 1134 (larger).

- `in_guest_dump`: the reader copies only when the guest is done.
  `HungRunLeavesEmitted` fails.
- `complete_with_loss`: the host trusts a gapless head and ignores the
  reader's count of dropped events. `CompleteMeansNoLoss` fails.
- `empty_is_complete`: the host calls an empty stream complete.
  `NoEmptyComplete` fails.

Six reach witnesses (`MC_flight_recorder_reach_*.cfg`) say a good outcome never
happens and TLC finds that it does (a complete trace with every event, a
no-answer setup, events kept after a kill, a visible loss, events kept by a
hung kill, an incomplete non-empty stream after a power cut), so the controls
do not pass for want of a good path.

## What it does not cover

Each abstraction with what it costs in closure and the slice that closes it:

- The test and its verdict, and R1(a): no variable here is read by the test.
  The cost: a recorder that changes a verdict is not caught here. S1's on/off
  test (the same guest test with the recorder on and off, comparing every
  verdict input) checks it.
- The marker sink: a refused or short write of `trace_marker` is not modelled.
  S3 models it with the sink.
- One CPU. The real instance has a ring per CPU, and `trace_pipe_raw` gives
  per-CPU pages, so the host file is interleaved and the strict order holds
  only after a merge. The cost: a bug in the merge is not caught. S4's host
  tool owns the merge.
- The counter as the event id. The counter is global and its slow path reads it
  twice, so numbers can be missing with no event lost. The cost: a real run can
  read `incomplete` where the model says `complete`; the model only shows that
  a `complete` verdict is safe. S1 measures how often gaps appear. A lost head
  (the stream does not start at the first event) is not modelled either; the
  host tool treats a first id the host cannot tie to the start as `incomplete`.
- Drop-newest only: the instance runs with `overwrite=0`, so the ring never
  loses its oldest page (the note says so).
- Atomic records. `trace_pipe_raw` moves whole pages, and a kill can leave a
  torn last record. The host tool treats a torn tail as `incomplete`.
- One boot. A power-cut test is two QEMU runs, and QEMU truncates a file
  chardev on open, so the design uses one file per boot (`flight-bootN.raw`).
  The cost: a harness that shared one path would lose boot 1's trace, and this
  model would not show it.
- The host's keep or delete by the test's verdict: not modelled. A host that
  deleted a timed-out run's file would go uncaught. S1's test covers it
  (a timed-out test keeps its file).

## Trace validation

None yet: no code emits the channel's events. S1 of the note builds the guest
reader and the host's keep or delete step; its trace spec comes with it, and
the gap line of `tools/repo_shape_models.txt` comes off then.
