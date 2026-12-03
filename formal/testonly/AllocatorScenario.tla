\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------- MODULE AllocatorScenario --------------------------
EXTENDS allocator

(***************************************************************************)
(* Historical rules at 90a42e5c: last brief, main rows and main branches.    *)
(* The original seed/bound/history and all drain/commit actions are retained.*)
(***************************************************************************)
BriefOnlyAllocate ==
    /\ ReadsOK
    /\ Len(history) < MaxAllocations
    /\ LET n == Maximum(rows \cup queued \cup lastBrief
                        \cup SeedMainBranches \cup {0}) + 1 IN
        /\ queued' = queued \cup {n}
        /\ history' = Append(history, n)
    /\ UNCHANGED <<unrelated, lastBrief, inflight, rows, readStatus,
                   issued, unsafeReadReturn>>

(***************************************************************************)
(* Mutation: still append issued, but forget to consult it at selection.   *)
(* No arbitrary erasure, duplicate guard, wraparound, or unlocked max-read. *)
(***************************************************************************)
WithoutIssued == TransientTaken
IgnoreReadFailure == TRUE

(***************************************************************************)
(* Reachability, not a safety promise: a deliberately false invariant must  *)
(* expose the fixed second return after the old race's two nonempty drains *)
(* without a clerk commit. The matching old trace ends in <<3, 3>> instead. *)
(***************************************************************************)
ReplacementUnreachable ==
    ~(history = <<3, 4>> /\ queued = {4} /\ lastBrief = {}
      /\ inflight = {3} /\ rows = {2})
=============================================================================
