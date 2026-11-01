\* SPDX-License-Identifier: MIT
---------------------------- MODULE flight_recorder ----------------------------
(***************************************************************************)
(* The flight recorder's capture channel (docs/plan/notes/kernel-tracing-  *)
(* 2026-10-31.md, "Flight recorder design").                               *)
(*                                                                         *)
(* A guest runs a test and emits trace events, numbered 1, 2, ... by the   *)
(* counter clock. They go into a small ring (the tracefs instance), a      *)
(* reader moves them into a console (a virtio-console port), and the host  *)
(* appends what arrives to a file. The host may end the guest: a timeout   *)
(* ends a hung one, and a power cut (F317) ends a running one at any step; *)
(* what the ring and the console held then is lost. The host reads the     *)
(* file and gives a verdict on the trace: "complete", "incomplete", or     *)
(* "noanswer" (the recorder never started: docs/rules/process/             *)
(* fail-no-answer.md).                                                     *)
(*                                                                         *)
(* The intent is R2 of the note: a hung or cut test leaves the trace of    *)
(* what happened before, and R5: a trace with a hole is never read as a    *)
(* complete one. Whether the test passes is outside this model on purpose: *)
(* no variable here is read by the test.                                   *)
(*                                                                         *)
(* Bounds, each with what it costs: MaxEvents, RingSize and ConsoleSize    *)
(* are small, so a run is a handful of events; the real ring and console   *)
(* are larger, and the model shows the shapes (a full ring drops, a full   *)
(* console blocks the reader), not their sizes. The host timeout is not    *)
(* time: without KillAnytime it fires only when the pipeline is quiet      *)
(* (nothing the reader or the delivery can do), which says the timeout is  *)
(* long against the pipeline's latency; with KillAnytime the kill comes at *)
(* any step and the model shows what is lost.                              *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC

CONSTANTS
    MaxEvents,     \* events the guest emits at most
    RingSize,      \* events the ring holds
    ConsoleSize,   \* records the console holds in flight
    KillAnytime,   \* the host (or a power cut) ends the guest at any step
    SetupMayFail,  \* the recorder's setup may fail (tracefs, instance, clock)
    Bug            \* "none", "in_guest_dump" or "complete_with_loss"

VARIABLES
    setup,      \* "pending", "ok" or "failed"
    guest,      \* "running", "hung", "done" or "dead"
    emitted,    \* events the guest emitted (ids 1..emitted)
    ring,       \* ids stored, not yet read
    console,    \* records in flight: [kind |-> "ev", id |-> n] or the stats
    hostfile,   \* ids the host kept, in order
    dropped,    \* events lost to ring overrun (the reader reports the count)
    lostKill,   \* events lost because the guest was ended
    statsSent,  \* the reader put its final count into the console
    hostStats,  \* the count the host received, or -1
    verdict,    \* the host's verdict on the trace: "none" until it decides
    diedHung    \* the guest was ended while hung

vars == <<setup, guest, emitted, ring, console, hostfile, dropped, lostKill,
          statsSent, hostStats, verdict, diedHung>>

Ev(n) == [kind |-> "ev", id |-> n]
Stats == [kind |-> "stats", id |-> 0]
IsEv(r) == r.kind = "ev"

EvCount(s) == Len(SelectSeq(s, IsEv))

Gapless == \A i \in 1..Len(hostfile) : hostfile[i] = i

-----------------------------------------------------------------------------
(* The state machine *)

Init ==
    /\ setup = "pending"
    /\ guest = "running"
    /\ emitted = 0
    /\ ring = <<>>
    /\ console = <<>>
    /\ hostfile = <<>>
    /\ dropped = 0
    /\ lostKill = 0
    /\ statsSent = FALSE
    /\ hostStats = -1
    /\ verdict = "none"
    /\ diedHung = FALSE

\* The recorder's setup, before the test body (the note's "Setup failure").
Setup ==
    /\ setup = "pending"
    /\ setup' \in IF SetupMayFail THEN {"ok", "failed"} ELSE {"ok"}
    /\ UNCHANGED <<guest, emitted, ring, console, hostfile, dropped, lostKill,
                   statsSent, hostStats, verdict, diedHung>>

\* A trace event. A full ring drops it: the counter clock still numbers it,
\* so the host sees a gap, and the reader counts it.
GuestEmit ==
    /\ guest = "running" /\ setup = "ok" /\ emitted < MaxEvents
    /\ emitted' = emitted + 1
    /\ IF Len(ring) < RingSize
          THEN /\ ring' = Append(ring, emitted + 1)
               /\ dropped' = dropped
          ELSE /\ ring' = ring
               /\ dropped' = dropped + 1
    /\ UNCHANGED <<setup, guest, console, hostfile, lostKill, statsSent,
                   hostStats, verdict, diedHung>>

\* The test hangs (F317's boot never reached the cut), or ends.
GuestHang ==
    /\ guest = "running" /\ setup # "pending"
    /\ guest' = "hung"
    /\ UNCHANGED <<setup, emitted, ring, console, hostfile, dropped, lostKill,
                   statsSent, hostStats, verdict, diedHung>>

GuestFinish ==
    /\ guest = "running" /\ setup # "pending"
    /\ guest' = "done"
    /\ UNCHANGED <<setup, emitted, ring, console, hostfile, dropped, lostKill,
                   statsSent, hostStats, verdict, diedHung>>

\* The reader streams an event into the console. in_guest_dump is the first
\* design, a guest process that copies the buffer after the test: it copies
\* only when the guest is done.
ReaderEnabled ==
    /\ setup = "ok" /\ guest # "dead"
    /\ ring # <<>> /\ Len(console) < ConsoleSize
    /\ (Bug # "in_guest_dump" \/ guest = "done")

ReaderRead ==
    /\ ReaderEnabled
    /\ console' = Append(console, Ev(Head(ring)))
    /\ ring' = Tail(ring)
    /\ UNCHANGED <<setup, guest, emitted, hostfile, dropped, lostKill,
                   statsSent, hostStats, verdict, diedHung>>

\* At a normal end the reader's last record is the count of dropped events.
SendStats ==
    /\ setup = "ok" /\ guest = "done" /\ ring = <<>> /\ ~statsSent
    /\ Len(console) < ConsoleSize
    /\ console' = Append(console, Stats)
    /\ statsSent' = TRUE
    /\ UNCHANGED <<setup, guest, emitted, ring, hostfile, dropped, lostKill,
                   hostStats, verdict, diedHung>>

\* QEMU writes what the console carries into the host file as it arrives.
DeliverEnabled == console # <<>> /\ guest # "dead"

Deliver ==
    /\ DeliverEnabled
    /\ console' = Tail(console)
    /\ IF IsEv(Head(console))
          THEN /\ hostfile' = Append(hostfile, Head(console).id)
               /\ hostStats' = hostStats
          ELSE /\ hostfile' = hostfile
               /\ hostStats' = dropped
    /\ UNCHANGED <<setup, guest, emitted, ring, dropped, lostKill, statsSent,
                   verdict, diedHung>>

\* The host ends the guest: a timeout on a hung one, or (KillAnytime) a cut
\* at any step. What the ring and the console held is gone. Without
\* KillAnytime the kill waits for a quiet pipeline.
KillGuest ==
    /\ \/ guest = "hung"
       \/ KillAnytime /\ guest = "running" /\ setup # "pending"
    /\ KillAnytime \/ (~ReaderEnabled /\ ~DeliverEnabled)
    /\ lostKill' = lostKill + Len(ring) + EvCount(console)
    /\ ring' = <<>>
    /\ console' = <<>>
    /\ guest' = "dead"
    /\ diedHung' = (guest = "hung")
    /\ UNCHANGED <<setup, emitted, hostfile, dropped, statsSent, hostStats,
                   verdict>>

\* The host reads the file and decides. Honest: "complete" needs the
\* reader's final count, zero, and no gap. complete_with_loss is the host that
\* trusts a gapless head and ignores the count, so a lost tail reads as
\* complete.
Decide ==
    IF setup = "failed" THEN "noanswer"
    ELSE IF Bug = "complete_with_loss"
            THEN (IF Gapless THEN "complete" ELSE "incomplete")
            ELSE (IF hostStats = 0 /\ Gapless THEN "complete"
                  ELSE "incomplete")

HostVerdict ==
    /\ verdict = "none" /\ setup # "pending"
    /\ \/ guest = "dead"
       \/ /\ guest = "done" /\ ring = <<>> /\ console = <<>>
          /\ (statsSent \/ setup = "failed")
    /\ verdict' = Decide
    /\ UNCHANGED <<setup, guest, emitted, ring, console, hostfile, dropped,
                   lostKill, statsSent, hostStats, diedHung>>

\* A finished run stays as it is.
Ended == verdict # "none" /\ UNCHANGED vars

Next == \/ Setup \/ GuestEmit \/ GuestHang \/ GuestFinish
        \/ ReaderRead \/ SendStats \/ Deliver \/ KillGuest
        \/ HostVerdict \/ Ended

Spec == /\ Init /\ [][Next]_vars
        /\ WF_vars(Setup) /\ WF_vars(GuestHang \/ GuestFinish)
        /\ WF_vars(ReaderRead) /\ WF_vars(SendStats) /\ WF_vars(Deliver)
        /\ WF_vars(KillGuest) /\ WF_vars(HostVerdict)

-----------------------------------------------------------------------------
(* Properties *)

TypeOK ==
    /\ setup \in {"pending", "ok", "failed"}
    /\ guest \in {"running", "hung", "done", "dead"}
    /\ emitted \in 0..MaxEvents
    /\ Len(ring) <= RingSize /\ Len(console) <= ConsoleSize
    /\ dropped \in 0..MaxEvents /\ lostKill \in 0..MaxEvents
    /\ hostStats \in -1..MaxEvents
    /\ verdict \in {"none", "complete", "incomplete", "noanswer"}

\* Every event the guest emitted is somewhere: kept, in flight, dropped to
\* overrun, or lost to the end of the guest. Nothing vanishes unaccounted.
Conservation ==
    emitted = Len(hostfile) + Len(ring) + EvCount(console) + dropped + lostKill

\* A kept stream is in the counter clock's order and holds only emitted ids.
HostFileSound ==
    /\ \A i \in 1..Len(hostfile) : hostfile[i] \in 1..emitted
    /\ \A i \in 1..(Len(hostfile) - 1) : hostfile[i] < hostfile[i + 1]

\* R5: a "complete" trace has every event the guest emitted.
CompleteMeansNoLoss ==
    verdict = "complete" => (setup = "ok" /\ Len(hostfile) = emitted)

\* R5: a recorder that never started is no answer, never "nothing found".
NoTraceIsNoAnswer ==
    (setup = "failed" /\ verdict # "none") => verdict = "noanswer"

\* R2: a hung guest ended by a timeout that waited for the pipeline leaves
\* every event it emitted and did not drop.
HungRunLeavesEmitted ==
    (~KillAnytime /\ diedHung) => lostKill = 0

\* The intent liveness: every run ends with a verdict, and a hung guest's
\* pipeline drains before anything ends it.
EveryRunEnds == <>(verdict # "none")
HungDrains == (guest = "hung") ~> (ring = <<>> /\ console = <<>>)

-----------------------------------------------------------------------------
(* Witnesses: each says a good outcome never happens; TLC finds that it does. *)

ReachComplete == verdict # "complete"
ReachNoAnswer == verdict # "noanswer"
ReachKeptAfterKill == ~(guest = "dead" /\ Len(hostfile) > 0)
ReachLossVisible == ~(verdict = "incomplete" /\ dropped > 0)

=============================================================================
