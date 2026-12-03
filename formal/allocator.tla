\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------------- MODULE allocator -----------------------------
(***************************************************************************)
(* dashboard_lanes.py: allocation, drain and delayed clerk commits. Each    *)
(* command is a whole transaction under main's dashboard lock. Token/Git    *)
(* parsing is abstracted to sets; README-allocator.md maps them to source.   *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS SeedRows, SeedSubjects, SeedMainBranches, SeedLaneBranches,
          MaxAllocations

(***************************************************************************)
(* history and unsafeReadReturn are observations only: neither participates *)
(* in max selection or guards against reuse. They retain violations that   *)
(* current queue/set membership alone would forget.                        *)
(***************************************************************************)
VARIABLES queued, unrelated, lastBrief, inflight, rows, history, readStatus,
          issued, unsafeReadReturn
vars == <<queued, unrelated, lastBrief, inflight, rows, history, readStatus,
          issued, unsafeReadReturn>>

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
    /\ issued = {}
    /\ unsafeReadReturn = FALSE

TransientTaken == rows \cup queued \cup lastBrief
                  \cup SeedSubjects \cup SeedMainBranches \cup SeedLaneBranches
Taken == issued \cup TransientTaken
ReadsOK == readStatus = "ok"

(***************************************************************************)
(* f_number_max/f_number: append/close issued BEFORE queueing and returning *)
(* the selected max+1, under the same lock. No crash or I/O failure is split *)
(* into this successful command; this is not an fsync durability claim.     *)
(***************************************************************************)
Allocate ==
    /\ ReadsOK
    /\ Len(history) < MaxAllocations
    /\ LET n == Maximum(Taken \cup {0}) + 1 IN
        /\ issued' = issued \cup {n}
        /\ queued' = queued \cup {n}
        /\ history' = Append(history, n)
    /\ unsafeReadReturn' = (unsafeReadReturn \/ readStatus # "ok")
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
    /\ UNCHANGED <<rows, history, readStatus, issued, unsafeReadReturn>>

EmptyDrain ==
    /\ queued = {} /\ ~unrelated
    /\ UNCHANGED vars

AddUnrelated ==
    /\ ~unrelated
    /\ unrelated' = TRUE
    /\ UNCHANGED <<queued, lastBrief, inflight, rows, history, readStatus,
                   issued, unsafeReadReturn>>

ClerkCommit ==
    /\ \E n \in inflight :
        /\ rows' = rows \cup {n}
        /\ inflight' = inflight \ {n}
    /\ UNCHANGED <<queued, unrelated, lastBrief, history, readStatus,
                   issued, unsafeReadReturn>>

(***************************************************************************)
(* merged_f_numbers/branch_f_numbers: either main or a participating lane's *)
(* read can fail. Error means no allocation return, even though main()     *)
(* itself exits zero. An absent followups file is instead SeedRows = {}.   *)
(***************************************************************************)
ReadOutcome ==
    /\ \E s \in ReadStates \ {readStatus} : readStatus' = s
    /\ UNCHANGED <<queued, unrelated, lastBrief, inflight, rows, history,
                   issued, unsafeReadReturn>>

Next == Allocate \/ Drain \/ EmptyDrain \/ AddUnrelated
        \/ ClerkCommit \/ ReadOutcome
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ queued \subseteq Ids /\ lastBrief \subseteq Ids
    /\ inflight \subseteq Ids /\ rows \subseteq Ids
    /\ unrelated \in BOOLEAN
    /\ history \in Seq(Ids) /\ Len(history) <= MaxAllocations
    /\ readStatus \in ReadStates
    /\ issued \subseteq Ids
    /\ unsafeReadReturn \in BOOLEAN

NeverTwice == \A i, j \in 1..Len(history) : i # j => history[i] # history[j]
IssuedCoversReturns == Returned \subseteq issued
WorkAccounted == queued \cup lastBrief \cup inflight \subseteq Returned
IssuedMonotone == [][issued \subseteq issued']_vars
FailClosed == ~unsafeReadReturn
SelectionAboveKnown ==
    [][Len(history') > Len(history) =>
       \A n \in issued \cup TransientTaken : history'[Len(history')] > n]_vars
=============================================================================
