\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE WritebackClockInd --------------------------
(***************************************************************************)
(* The timer's wait (formal/writeback_clock.tla) by induction, for any     *)
(* setting of the clocks that CInit allows and any number of changes, at   *)
(* most four with a row at once. ../apalache-trial-2026-12-28.md says how  *)
(* to run it. No test runs this file.                                      *)
(***************************************************************************)
EXTENDS writeback_clock, Apalache
\* Any setting of the kernel's clocks, the disk's and dcfs's wait, under the
\* three conditions the proof needs. One expiry, unchanged.
CAny == /\ Expiries = Gen(1) /\ Expiries # {} /\ (\A e \in Expiries : e >= 1)
        /\ Period \in Nat /\ Period >= 1
        /\ CommitEvery \in Nat /\ CommitEvery >= 1
        /\ WriteTime \in Nat /\ SpinDown \in Nat /\ SpinDown >= 1
        /\ SendsAlways \in BOOLEAN
        /\ Margin \in Nat /\ MostWait \in Nat /\ Changes \in Nat
W == Wait(expiry)
\* The three conditions. Without any one of them the step fails.
CInit == CAny /\ \A e \in Expiries : /\ e + Period <= Wait(e)
                                     /\ CommitEvery < Wait(e)
                                     /\ Wait(e) < SpinDown
\* Without the condition on the commit interval.
CNoCommit == CAny /\ \A e \in Expiries : /\ e + Period <= Wait(e)
                                         /\ Wait(e) < SpinDown
\* Ticks to the next wakeup that has not run yet.
ToFlusher == IF flusher = 0 /\ "flusher" \in ran THEN Period ELSE flusher
ToCommit == IF commit = 0 /\ "commit" \in ran THEN CommitEvery ELSE commit
\* @type: ($c) => Bool;
Row(c) == /\ c.age >= 0 /\ c.st \in States
          /\ c.for >= 0 /\ c.age <= W
          \* The disk's last I/O is no older than the change, or the kernel's
          \* own is still to come and comes before the wait is over.
          /\ \/ quiet <= c.age
             \/ c.st = "dirty"
             \/ c.st = "trans" /\ c.age + ToCommit <= CommitEvery
          /\ c.st = "dirty" => c.age + ToFlusher <= expiry + Period - 1
Ind == /\ expiry \in Expiries /\ left >= 0
       /\ flusher >= 0 /\ flusher < Period
       /\ commit >= 0 /\ commit < CommitEvery
       /\ ran \subseteq {"flusher", "commit"}
       /\ quiet >= 0 /\ quiet <= SpinDown
       /\ \A c \in ch : Row(c)
       /\ NeverWakes /\ NotSooner
\* The conditions one at a time taken back: the step fails under each.
CNoShort == CAny /\ \A e \in Expiries : /\ CommitEvery < Wait(e)
                                        /\ Wait(e) < SpinDown
CNoLong == CAny /\ \A e \in Expiries : /\ CommitEvery < Wait(e)
                                       /\ e + Period <= Wait(e)
IndInit == /\ expiry = Gen(1) /\ ch = Gen(4) /\ left = Gen(1)
           /\ flusher = Gen(1) /\ commit = Gen(1) /\ quiet = Gen(1)
           /\ ran \in SUBSET {"flusher", "commit"}
           /\ woke \in BOOLEAN /\ early \in BOOLEAN
           /\ Ind
=============================================================================
