\* SPDX-License-Identifier: MIT
-------------------------- MODULE AllocatorScenario --------------------------
(***************************************************************************)
(* Post-fix brief-only allocator in dashboard_lanes.py at 90a42e5c. Commands *)
(* are whole dashboard-lock transactions, not competing max-read fragments. *)
(* This finite harness keeps returned numbers, not just current membership. *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS SeedRows, SeedSubjects, SeedMainBranches, SeedLaneBranches,
          MaxAllocations

VARIABLES queued, unrelated, lastBrief, inflight, rows, history, readStatus
vars == <<queued, unrelated, lastBrief, inflight, rows, history, readStatus>>

Seeds == SeedRows \cup SeedSubjects \cup SeedMainBranches \cup SeedLaneBranches
Maximum(s) == CHOOSE n \in s : \A m \in s : n >= m
Ids == 1..(Maximum(Seeds \cup {0}) + MaxAllocations)
Returned == {history[i] : i \in 1..Len(history)}
ReadStates == {"ok", "mainError", "laneError"}

Init ==
    /\ queued = {}
    /\ unrelated = FALSE
    /\ lastBrief = {}
    /\ inflight = {}
    /\ rows = SeedRows
    /\ history = <<>>
    /\ readStatus = "ok"

(***************************************************************************)
(* f_number_max/f_number: old rules have no permanent issued store. These   *)
(* seeds have no subjects or lane branches; their later inclusion cannot    *)
(* explain away a number lost from the saved brief before a clerk commit.  *)
(***************************************************************************)
Taken == rows \cup queued \cup lastBrief \cup SeedMainBranches
Allocate ==
    /\ readStatus = "ok"
    /\ Len(history) < MaxAllocations
    /\ LET n == Maximum(Taken \cup {0}) + 1 IN
        /\ queued' = queued \cup {n}
        /\ history' = Append(history, n)
    /\ UNCHANGED <<unrelated, lastBrief, inflight, rows, readStatus>>

(***************************************************************************)
(* clerk_drain: only a NONEMPTY queue replaces the saved brief. inflight is *)
(* the clerk's outstanding work, distinct from the allocator-visible brief. *)
(***************************************************************************)
Drain ==
    /\ queued # {} \/ unrelated
    /\ lastBrief' = queued
    /\ inflight' = inflight \cup queued
    /\ queued' = {}
    /\ unrelated' = FALSE
    /\ UNCHANGED <<rows, history, readStatus>>

EmptyDrain ==
    /\ queued = {} /\ ~unrelated
    /\ UNCHANGED vars

AddUnrelated ==
    /\ ~unrelated
    /\ unrelated' = TRUE
    /\ UNCHANGED <<queued, lastBrief, inflight, rows, history, readStatus>>

ClerkCommit ==
    /\ \E n \in inflight :
        /\ rows' = rows \cup {n}
        /\ inflight' = inflight \ {n}
    /\ UNCHANGED <<queued, unrelated, lastBrief, history, readStatus>>

ReadOutcome ==
    /\ \E s \in ReadStates \ {readStatus} : readStatus' = s
    /\ UNCHANGED <<queued, unrelated, lastBrief, inflight, rows, history>>

Next == Allocate \/ Drain \/ EmptyDrain \/ AddUnrelated
        \/ ClerkCommit \/ ReadOutcome
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ queued \subseteq Ids /\ lastBrief \subseteq Ids
    /\ inflight \subseteq Ids /\ rows \subseteq Ids
    /\ unrelated \in BOOLEAN
    /\ history \in Seq(Ids) /\ Len(history) <= MaxAllocations
    /\ readStatus \in ReadStates

NeverTwice == \A i, j \in 1..Len(history) : i # j => history[i] # history[j]
=============================================================================
