\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------------- MODULE flight_recorder ----------------------------
(***************************************************************************)
(* The flight recorder's capture channel (docs/plan/notes/kernel-tracing-  *)
(* 2026-10-31.md, "Flight recorder design").                               *)
(*                                                                         *)
(* A guest runs a test and emits trace events, numbered 1, 2, ... by the   *)
(* counter clock. They go into a small ring (the tracefs instance), a      *)
(* reader moves them into a console (a virtio-console port), and the host  *)
(* appends what arrives to a file. The reader's first record says whether  *)
(* its setup worked. At a normal end the reader stops tracing, drains the  *)
(* ring and sends a last record with the count of events the ring dropped; *)
(* init waits until that record has been written out before it powers the  *)
(* guest off (today's `sync; sleep 0.2; reboot -f` of test/qemu/guest/     *)
(* init:390-403 does not wait: reboot_without_wait). The host may also end *)
(* the guest: a timeout ends a hung one, and a power cut (F317) ends it at *)
(* any step; what the ring and the console held is lost. The host decides  *)
(* only after the guest is off or dead, and only from what it received, and *)
(* gives a verdict on the trace: "complete", "incomplete" or "noanswer".   *)
(* For R5 of the note only "complete" is an answer: "incomplete" (a hole,  *)
(* a missing count) and "noanswer" (no setup record, a failed setup, an    *)
(* empty stream) both say the trace cannot be relied on (docs/rules/       *)
(* process/fail-no-answer.md).                                             *)
(*                                                                         *)
(* The intent is R2 of the note, a hung or cut test leaves the trace of    *)
(* what happened before, and R5. The test and its verdict are outside the  *)
(* model; formal/README-flight-recorder.md lists the other abstractions    *)
(* and what each costs.                                                    *)
(*                                                                         *)
(* Bounds: MaxEvents, RingSize and ConsoleSize are small, so a run is a    *)
(* handful of events (MC_flight_recorder_larger.cfg checks bigger ones).   *)
(* The host timeout is not time: it fires only when the pipeline can move  *)
(* no event emitted before the hang (a long timeout), though events        *)
(* emitted after the hang may still be in flight; ReaderMayStall is the    *)
(* hang that stalls the reader too, and KillAnytime the timeout and the    *)
(* power cut at any step.                                                  *)
(***************************************************************************)
EXTENDS Integers, FiniteSets, Sequences, TLC

CONSTANTS
    MaxEvents,       \* events the guest emits at most
    RingSize,        \* events the ring holds
    ConsoleSize,     \* records the console holds in flight
    KillAnytime,     \* the host (or a power cut) ends the guest at any step
    SetupMayFail,    \* the recorder's setup may fail, wholly or partly
    ReaderMayStall,  \* a hung guest also stalls the reader
    Bug              \* "none", "in_guest_dump", "complete_with_loss",
                     \* "empty_is_complete", "reboot_without_wait",
                     \* "ignore_setup", "missing_count_is_zero"

VARIABLES
    setup,      \* the guest's view: "pending", "ok", "partial" (the recorder
                \* runs, but its clock or an event is not set) or "failed"
    guest,      \* "running", "hung", "done", "off" (a normal end), "dead"
    traceOn,    \* the instance records events
    emitted,    \* events the guest emitted (ids 1..emitted)
    ring,       \* ids stored, not yet read
    console,    \* records in flight (a guest-side queue until delivered)
    helloSent,  \* the reader put its setup record into the console
    statsSent,  \* the reader put its final count into the console
    dropped,    \* events lost to ring overrun
    lostSet,    \* ids lost because the guest was ended
    hangMark,   \* events emitted when the guest hung, or -1
    diedHung,   \* the guest was ended while hung
    offNormal,  \* the guest powered off at a normal end
    hostfile,   \* ids the host kept, in order
    hostSetup,  \* what the host learned of the setup: "unknown", "ok", "failed"
    hostStats,  \* the count the host received, or -1
    verdict     \* the host's verdict: "none" until it decides

vars == <<setup, guest, traceOn, emitted, ring, console, helloSent, statsSent,
          dropped, lostSet, hangMark, diedHung, offNormal, hostfile,
          hostSetup, hostStats, verdict>>

\* A console record: an event (id), the setup record (id 1 for ok) and the
\* final count (id is the count).
Rec(k, n) == [kind |-> k, id |-> n]
IsEv(r) == r.kind = "ev"
EvIds(s) == {s[i].id : i \in {j \in 1..Len(s) : IsEv(s[j])}}
RingIds == {ring[i] : i \in 1..Len(ring)}

Gapless == \A i \in 1..Len(hostfile) : hostfile[i] = i

Recording == setup \in {"ok", "partial"}
Alive == guest \notin {"off", "dead"}

-----------------------------------------------------------------------------
(* The state machine *)

Init ==
    /\ setup = "pending" /\ guest = "running" /\ traceOn = TRUE
    /\ emitted = 0 /\ ring = <<>> /\ console = <<>>
    /\ helloSent = FALSE /\ statsSent = FALSE
    /\ dropped = 0 /\ lostSet = {} /\ hangMark = -1 /\ diedHung = FALSE
    /\ offNormal = FALSE
    /\ hostfile = <<>> /\ hostSetup = "unknown" /\ hostStats = -1
    /\ verdict = "none"

\* The recorder's setup, before the test body (the note's "Setup failure").
Setup ==
    /\ setup = "pending"
    /\ setup' \in IF SetupMayFail THEN {"ok", "partial", "failed"} ELSE {"ok"}
    /\ UNCHANGED <<guest, traceOn, emitted, ring, console, helloSent, statsSent,
                   dropped, lostSet, hangMark, diedHung, offNormal, hostfile,
                   hostSetup, hostStats, verdict>>

\* The reader's first record tells the host how setup went, over the same
\* console; a host that gets none learns nothing.
HelloEnabled ==
    /\ setup # "pending" /\ ~helloSent /\ Alive
    /\ Len(console) < ConsoleSize

Hello ==
    /\ HelloEnabled
    /\ console' = Append(console, Rec("hello", IF setup = "ok" THEN 1 ELSE 0))
    /\ helloSent' = TRUE
    /\ UNCHANGED <<setup, guest, traceOn, emitted, ring, statsSent, dropped,
                   lostSet, hangMark, diedHung, offNormal, hostfile, hostSetup,
                   hostStats, verdict>>

\* A trace event, while the instance records: the test runs, hangs, or has
\* ended and init keeps running. A full ring drops it; the counter clock
\* still numbers it, so the host sees a gap, and the reader counts it.
GuestEmit ==
    /\ Alive /\ Recording /\ traceOn /\ emitted < MaxEvents
    /\ emitted' = emitted + 1
    /\ IF Len(ring) < RingSize
          THEN /\ ring' = Append(ring, emitted + 1)
               /\ dropped' = dropped
          ELSE /\ ring' = ring
               /\ dropped' = dropped + 1
    /\ UNCHANGED <<setup, guest, traceOn, console, helloSent, statsSent, lostSet,
                   hangMark, diedHung, offNormal, hostfile, hostSetup,
                   hostStats, verdict>>

\* The test hangs (F317's boot never reached the cut), or ends.
GuestHang ==
    /\ guest = "running" /\ setup # "pending"
    /\ guest' = "hung" /\ hangMark' = emitted
    /\ UNCHANGED <<setup, traceOn, emitted, ring, console, helloSent, statsSent,
                   dropped, lostSet, diedHung, offNormal, hostfile, hostSetup,
                   hostStats, verdict>>

GuestFinish ==
    /\ guest = "running" /\ setup # "pending"
    /\ guest' = "done"
    /\ UNCHANGED <<setup, traceOn, emitted, ring, console, helloSent, statsSent,
                   dropped, lostSet, hangMark, diedHung, offNormal, hostfile,
                   hostSetup, hostStats, verdict>>

\* At a normal end the reader stops tracing before its last drain, so no
\* event arrives after the count is taken.
StopTracing ==
    /\ guest = "done" /\ traceOn
    /\ traceOn' = FALSE
    /\ UNCHANGED <<setup, guest, emitted, ring, console, helloSent, statsSent,
                   dropped, lostSet, hangMark, diedHung, offNormal, hostfile,
                   hostSetup, hostStats, verdict>>

\* The reader streams an event into the console, after its setup record.
\* in_guest_dump is the first design, a guest process that copies the buffer
\* after the test: it copies only when the guest is done. ReaderMayStall: a
\* hang stalls it too.
ReaderEnabled ==
    /\ Recording /\ helloSent /\ Alive
    /\ ring # <<>> /\ Len(console) < ConsoleSize
    /\ (Bug # "in_guest_dump" \/ guest = "done")
    /\ ~(ReaderMayStall /\ guest = "hung")

ReaderRead ==
    /\ ReaderEnabled
    /\ console' = Append(console, Rec("ev", Head(ring)))
    /\ ring' = Tail(ring)
    /\ UNCHANGED <<setup, guest, traceOn, emitted, helloSent, statsSent, dropped,
                   lostSet, hangMark, diedHung, offNormal, hostfile, hostSetup,
                   hostStats, verdict>>

\* At a normal end the reader's last record is the count of dropped events.
SendStats ==
    /\ Recording /\ helloSent /\ guest = "done" /\ ~traceOn /\ ring = <<>>
    /\ ~statsSent /\ Len(console) < ConsoleSize
    /\ console' = Append(console, Rec("stats", dropped))
    /\ statsSent' = TRUE
    /\ UNCHANGED <<setup, guest, traceOn, emitted, ring, helloSent, dropped,
                   lostSet, hangMark, diedHung, offNormal, hostfile, hostSetup,
                   hostStats, verdict>>

\* QEMU writes what the console carries into the host file as it arrives,
\* and the host learns the setup and the count from the records, not from the
\* guest's variables.
DeliverEnabled == console # <<>> /\ guest # "dead"

Deliver ==
    /\ DeliverEnabled
    /\ console' = Tail(console)
    /\ LET r == Head(console)
       IN /\ hostfile' = IF IsEv(r) THEN Append(hostfile, r.id) ELSE hostfile
          /\ hostSetup' = IF r.kind = "hello"
                             THEN (IF r.id = 1 THEN "ok" ELSE "failed")
                             ELSE hostSetup
          /\ hostStats' = IF r.kind = "stats" THEN r.id ELSE hostStats
    /\ UNCHANGED <<setup, guest, traceOn, emitted, ring, helloSent, statsSent,
                   dropped, lostSet, hangMark, diedHung, offNormal, verdict>>

\* A normal end: init waits until the reader's last record has been written
\* out, then powers the guest off. reboot_without_wait is today's init: it
\* reboots as soon as the test ends, and whatever the ring and the console
\* held is lost.
GuestOff ==
    /\ guest = "done"
    /\ \/ Bug = "reboot_without_wait"
       \/ /\ ~traceOn /\ ring = <<>> /\ console = <<>> /\ helloSent
          /\ (statsSent \/ ~Recording)
    /\ lostSet' = lostSet \cup RingIds \cup EvIds(console)
    /\ ring' = <<>> /\ console' = <<>>
    /\ guest' = "off" /\ offNormal' = TRUE
    /\ UNCHANGED <<setup, traceOn, emitted, helloSent, statsSent, dropped,
                   hangMark, diedHung, hostfile, hostSetup, hostStats, verdict>>

\* The timeout waits for the pipeline to move every event emitted before the
\* hang, and for the setup record: events emitted after the hang may still be
\* in flight when it fires. (A timeout on a hung guest, long against the
\* pipeline's latency; with KillAnytime it fires at any step.)
PreHangInConsole ==
    \E i \in 1..Len(console) :
        \/ console[i].kind = "hello"
        \/ console[i].kind = "ev" /\ console[i].id <= hangMark
PreHangMovable ==
    \/ HelloEnabled
    \/ DeliverEnabled /\ PreHangInConsole
    \/ ReaderEnabled /\ Head(ring) <= hangMark

Lose ==
    /\ lostSet' = lostSet \cup RingIds \cup EvIds(console)
    /\ ring' = <<>> /\ console' = <<>>
    /\ guest' = "dead" /\ diedHung' = (guest = "hung")
    /\ UNCHANGED <<setup, traceOn, emitted, helloSent, statsSent, dropped,
                   hangMark, offNormal, hostfile, hostSetup, hostStats, verdict>>

Timeout ==
    /\ guest = "hung"
    /\ KillAnytime \/ ~PreHangMovable
    /\ Lose

\* A power cut: at any step, in setup, running, or after the test. It is not
\* fair: a run that is never cut ends on its own.
PowerCut ==
    /\ KillAnytime /\ guest \in {"running", "done"}
    /\ Lose

\* The host reads what it received and decides, after the guest is off or
\* dead. Honest: "complete" needs the setup record, a non-empty stream and a
\* final count of zero. complete_with_loss trusts a gapless head and ignores
\* the count; empty_is_complete does not look at an empty stream; ignore_setup
\* does not look at the setup record; missing_count_is_zero reads no count as
\* zero.
Decide ==
    IF hostSetup # "ok" /\ Bug # "ignore_setup" THEN "noanswer"
    ELSE IF Len(hostfile) = 0 /\ Bug # "empty_is_complete" THEN "noanswer"
    ELSE IF Bug = "complete_with_loss"
            THEN (IF Gapless THEN "complete" ELSE "incomplete")
    ELSE IF Bug = "missing_count_is_zero"
            THEN (IF hostStats <= 0 THEN "complete" ELSE "incomplete")
    ELSE (IF hostStats = 0 THEN "complete" ELSE "incomplete")

HostVerdict ==
    /\ verdict = "none" /\ guest \in {"off", "dead"}
    /\ verdict' = Decide
    /\ UNCHANGED <<setup, guest, traceOn, emitted, ring, console, helloSent,
                   statsSent, dropped, lostSet, hangMark, diedHung, offNormal,
                   hostfile, hostSetup, hostStats>>

Next == \/ Setup \/ Hello \/ GuestEmit \/ GuestHang \/ GuestFinish
        \/ StopTracing \/ ReaderRead \/ SendStats \/ Deliver \/ GuestOff
        \/ Timeout \/ PowerCut \/ HostVerdict

Spec == /\ Init /\ [][Next]_vars
        /\ WF_vars(Setup) /\ WF_vars(Hello) /\ WF_vars(GuestHang \/ GuestFinish)
        /\ WF_vars(StopTracing) /\ WF_vars(ReaderRead) /\ WF_vars(SendStats)
        /\ WF_vars(Deliver) /\ WF_vars(GuestOff) /\ WF_vars(Timeout)
        /\ WF_vars(HostVerdict)

-----------------------------------------------------------------------------
(* Properties *)

TypeOK ==
    /\ setup \in {"pending", "ok", "partial", "failed"}
    /\ guest \in {"running", "hung", "done", "off", "dead"}
    /\ traceOn \in BOOLEAN /\ helloSent \in BOOLEAN /\ statsSent \in BOOLEAN
    /\ diedHung \in BOOLEAN /\ offNormal \in BOOLEAN
    /\ emitted \in 0..MaxEvents
    /\ ring \in Seq(1..MaxEvents) /\ Len(ring) <= RingSize
    /\ console \in Seq([kind : {"hello", "ev", "stats"}, id : 0..MaxEvents])
    /\ Len(console) <= ConsoleSize
    /\ hostfile \in Seq(1..MaxEvents)
    /\ dropped \in 0..MaxEvents /\ lostSet \subseteq 1..MaxEvents
    /\ hangMark \in -1..MaxEvents /\ hostStats \in -1..MaxEvents
    /\ hostSetup \in {"unknown", "ok", "failed"}
    /\ verdict \in {"none", "complete", "incomplete", "noanswer"}

\* Every event the guest emitted is somewhere: kept, in flight, dropped to
\* overrun, or lost to the end of the guest. Nothing vanishes unaccounted.
Conservation ==
    emitted = Len(hostfile) + Len(ring) + Cardinality(EvIds(console))
              + dropped + Cardinality(lostSet)

\* A kept stream is in the counter clock's order and holds only emitted ids.
HostFileSound ==
    /\ \A i \in 1..Len(hostfile) : hostfile[i] \in 1..emitted
    /\ \A i \in 1..(Len(hostfile) - 1) : hostfile[i] < hostfile[i + 1]

\* R2 for any end: with no overrun, the kept stream is a prefix of what the
\* guest wrote (a kill loses only the newest events).
KeptIsPrefix == dropped = 0 => Gapless

\* The file only grows, by appending: the assumption that what QEMU wrote
\* before the guest was ended stays (note, "Unverified, and open").
AppendOnly ==
    [][/\ Len(hostfile') >= Len(hostfile)
       /\ SubSeq(hostfile', 1, Len(hostfile)) = hostfile]_vars

\* R5: a "complete" trace has every event the guest emitted.
CompleteMeansNoLoss == verdict = "complete" => Len(hostfile) = emitted

\* R5: an empty trace is no answer.
NoEmptyComplete == verdict = "complete" => Len(hostfile) > 0

\* R5: a recorder the host did not hear start cleanly is no answer, never
\* "nothing found", even when events flow after a partial setup.
NoTraceIsNoAnswer ==
    (hostSetup # "ok" /\ verdict # "none") => verdict = "noanswer"

\* R2: a normal end with no overrun gives a complete trace: init's handshake
\* keeps the last records.
NormalEndComplete ==
    (verdict # "none" /\ offNormal /\ dropped = 0 /\ emitted > 0
     /\ hostSetup = "ok") => verdict = "complete"

\* R2: a hung guest ended by a timeout that waited for the pipeline to move
\* the events it emitted before the hang loses none of them (it may lose
\* events emitted after).
HungRunLeavesEmitted ==
    (diedHung /\ ~KillAnytime /\ ~ReaderMayStall)
        => \A i \in lostSet : i > hangMark

\* The intent liveness: every run ends with a verdict, and a hung guest's
\* pipeline moves every event emitted before the hang.
PreHangDrained ==
    /\ \A i \in RingIds : i > hangMark
    /\ ~PreHangInConsole
EveryRunEnds == <>(verdict # "none")
HungDrains == (guest = "hung") ~> PreHangDrained

-----------------------------------------------------------------------------
(* Witnesses: each says a good outcome never happens; TLC finds that it does. *)

ReachComplete == verdict # "complete" \/ emitted < MaxEvents
ReachNoAnswer == ~(verdict = "noanswer" /\ hostSetup = "failed")
ReachKeptAfterKill == ~(guest = "dead" /\ Len(hostfile) > 0)
ReachLossVisible == ~(verdict = "incomplete" /\ dropped > 0)
ReachHungKept == ~(diedHung /\ Len(hostfile) > 0)
ReachHungLost == ~(diedHung /\ lostSet # {})
ReachLostToKill ==
    ~(lostSet # {} /\ Len(hostfile) > 0 /\ verdict = "incomplete")

=============================================================================
