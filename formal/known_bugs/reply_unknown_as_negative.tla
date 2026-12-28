\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE reply_unknown_as_negative --------------------
(***************************************************************************)
(* A stale negative (step 12.7b): a lookup whose probe the fill guard      *)
(* refuses to record answers from the cache instead of from what it read,  *)
(* and takes the name's unknown row for a negative entry (the              *)
(* LookupResult::kUnknown that LookupOrPopulate must never return). Put in  *)
(* by overriding ResolveCommit from the configuration. Without the         *)
(* kernel's lock (the coroutine future): with it, no mutation overlaps a   *)
(* lookup and the guard never refuses. The answer is not served from a     *)
(* known record and changes none, so no invariant sees it.                 *)
(*                                                                         *)
(* Expected: ReplyObservable is violated: a exists (o1); a lookup of a     *)
(* finds nothing cached and probes it, reading o1; a create of a runs      *)
(* phase 1 (a unknown; its syscall will fail with EEXIST); the probe       *)
(* cannot be recorded (a mutation is in flight), and the lookup replies a  *)
(* negative entry from the unknown row: a existed at every instant between *)
(* the lookup's call and its reply.                                        *)
(***************************************************************************)
EXTENDS MC

\* RNCommit, but for the answer of a refused record.
ResolveUnknownAsNegative(p) ==
    /\ IF At(p, "RN_commit") /\ ~CanFillAt(ps[p].lk, ps[p].snap)
       THEN LET r == ps[p]
                v == dbCur.dent[r.lk]
            IN /\ UnchangedDB
               /\ Then(p, [r EXCEPT !.pc = r.cont,
                                    !.res = FoundOrNeg(r.lk,
                                              IF v \in Objs THEN v ELSE NoObj),
                                    !.lk = None, !.cont = None, !.snap = 0,
                                    !.nsys = RecountedAt(r, FALSE),
                                    !.rdObj = NoObj])
               /\ UnchangedBacking /\ UnchangedGuards
               /\ UNCHANGED <<servedWrong, stamp>>
       ELSE RNCommit(p)
    /\ F
=============================================================================
