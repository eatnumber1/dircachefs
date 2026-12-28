# The flight-recorder model

The model is `flight_recorder.tla`. The design, the requirements (R1 to R5) and
the production path are in
[`docs/plan/notes/kernel-tracing-2026-10-31.md`](../docs/plan/notes/kernel-tracing-2026-10-31.md),
"Flight recorder design". The model was written for that note's review: the
Opus deciding review found that the first design, a guest process dumping a
buffer after the test, leaves nothing when the host kills the guest, which is
what F317 needed the recorder for. Two later Opus reviews of the model itself
(2026-10-31) shaped it: the host decides only from what it received, an empty
trace and a partial setup are no answer, a hung guest keeps emitting, the guest
can end at any step, and a normal end needs init to wait for the reader.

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
first record says whether its setup worked (`ok`, `partial`: the recorder runs
but its clock or an event is not set, or `failed`: it does not run). At a normal
end the reader stops tracing, drains the ring and sends a last record with the
count of dropped events, and init waits until that record has been written out
before it powers the guest off. The guest's init does wait:
`flight_recorder stop` sends the last pages and the counters and drains the
console port before `reboot -f`
(`@bedrock//test/qemu:guest/flight_recorder.cc`). The host may also end the
guest: a timeout ends a hung one, and with `KillAnytime` a timeout or a power
cut ends it at any step (in setup, running, hung or after the test); what the
ring and the console held is lost.

The host decides only after the guest is off or dead, and only from what it
received: `complete` needs a clean setup record, a non-empty stream and a final
count of zero. Anything else is `incomplete` (a missing or nonzero count) or
`noanswer` (no setup record, a failed or partial setup, an empty stream). For
R5 only `complete` is an answer. The count decides, not the gaps: the count
being zero already implies no event was dropped, and a gap in the ids with a
zero count is something only a real counter produces, which the host tool
treats as `incomplete` (below).

The host timeout is not time. It fires only when the pipeline can move no event
emitted before the hang and no setup record is in flight (a timeout long against
the pipeline's latency); events emitted after the hang, which the hung guest
keeps producing, may still be in flight, and are lost. `ReaderMayStall` is the
hang that stalls the reader too: the timeout then loses events emitted before
the hang as well, visibly. The power cut is not fair, so a run that is never cut
ends on its own.

## Properties

- `Conservation`: every emitted event is kept, in flight, dropped to overrun or
  lost to the end of the guest; none vanishes.
- `HostFileSound`: the kept stream is in order and holds only emitted ids.
- `KeptIsPrefix` and `AppendOnly` (R2): with no overrun the kept stream is a
  prefix of what the guest wrote, and the file only grows by appending. The
  second one names the assumption that what QEMU wrote before the guest was
  ended stays on the host (unverified; S1's test kills a guest to check it).
- `CompleteMeansNoLoss`, `NoEmptyComplete` and `NoTraceIsNoAnswer` (R5): a
  `complete` trace has every emitted event and at least one; a recorder the host
  did not hear start cleanly is `noanswer`, also when events flow after a
  partial setup.
- `NormalEndComplete` (R2): a normal end with no overrun and a clean setup is
  `complete`: init's wait keeps the last records.
- `HungRunLeavesEmitted` (R2): a hung guest ended by a timeout that waited for
  the pipeline loses none of the events it emitted before the hang (it may lose
  later ones; `ReachHungLost` shows it does).
- `EveryRunEnds` and `HungDrains`: the intent liveness, under weak fairness of
  the reader, the delivery, the end of the guest, the timeout and the host's
  verdict.

## Configurations and known bugs

`MC_flight_recorder.cfg` is the main one and the control of the known bugs
(673 distinct states, from TLC). `MC_flight_recorder_kill_anytime.cfg` lets the
guest end at any step (1135), `MC_flight_recorder_reader_stall.cfg` lets a hang
stall the reader (513), and `MC_flight_recorder_larger.cfg` (1419) and
`MC_flight_recorder_larger_kill_anytime.cfg` (2253) check larger bounds (4
events, ring 2, console 2), without and with the cut.

- `in_guest_dump`: the reader copies only when the guest is done.
  `HungRunLeavesEmitted` fails.
- `complete_with_loss`: the host trusts a gapless head and ignores the
  reader's count of dropped events. `CompleteMeansNoLoss` fails.
- `empty_is_complete`: the host calls an empty stream complete.
  `NoEmptyComplete` fails.
- `reboot_without_wait`: init reboots as soon as the test ends, as init did
  before the recorder. `NormalEndComplete` fails: the tail and the count are
  lost.
- `ignore_setup`: the host does not look at the setup record, so a partial
  setup that still streams events reads complete. `NoTraceIsNoAnswer` fails.
- `missing_count_is_zero`: the host reads a missing count as zero, run with
  `KillAnytime`. `CompleteMeansNoLoss` fails.

Seven reach witnesses (`MC_flight_recorder_reach_*.cfg`) say a good outcome
never happens and TLC finds that it does (a complete trace with every event, a
failed setup ending in no answer, events kept after a kill, a visible loss,
events kept by a hung kill, events lost by a hung kill after the hang, an
incomplete non-empty stream after a power cut), so the controls do not pass for
want of a good path.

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
- The counter as the event id, and the count as the decider. The counter is
  global and its slow path reads it twice, so numbers can be missing with no
  event lost. The cost: a real run can read `incomplete` (the host tool treats
  any gap as `incomplete`) where the model says `complete`; the model shows that
  a `complete` verdict is safe, not that real runs reach it. S1 measures how
  often gaps appear. The first counter value of a real instance is not 1 (a
  guest probe printed 2), so the reader writes a start marker as its first
  record and the host tool counts ids from there (the model's ids 1, 2, ... are
  counted from the start marker). A lost head (the first record the host kept is
  not the start marker) is not modelled; the host tool treats it as
  `incomplete`.
- A console that never loses data. The model cannot show a reader's own count
  of records sent disagreeing with the records kept; the cost is a host that
  loses data on its side (a full outputs disk) while the count reads zero. S1's
  host step checks the write.
- Drop-newest only: the instance runs with `overwrite=0`, so the ring never
  loses its oldest page (the note says so).
- Atomic records. `trace_pipe_raw` moves whole pages, and a kill can leave a
  torn last record. The host tool treats a torn tail as `incomplete`.
- One boot. A power-cut test is two QEMU runs, and QEMU truncates a file
  chardev on open, so the design uses one file per boot (`flight-bootN.raw`).
  The cost: a harness that shared one path would lose boot 1's trace, and this
  model would not show it.
- Every run keeps its file. The cost: a harness that deleted, or skipped
  checking, a cut or timed-out run's file would go uncaught here. S1.2f's
  time-limit kill test checks that such a run keeps a checked file; a delete
  rule, if S6 adds one, is modelled with it.
- A hang during setup itself, and the host decision racing a file still being
  written (the host decides only after the guest is off or dead, which the
  model takes as the file being final).

## Trace validation

None yet. The guest reader (`@bedrock//test/qemu:guest/flight_recorder.cc`)
streams the channel's records, and the host checks the kept file
(`CheckRecorderStream` in `@bedrock//test/qemu:flight_recorder_check.cc`, over
the decoder in `@bedrock//test/qemu:flight_stream.cc`), but nothing turns them
into a trace this spec can read (S4 builds the decoder's JSON). The trace spec
and the removal of the gap line of `tools/repo_shape_models.txt` are S4/S5's.
