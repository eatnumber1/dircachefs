\* SPDX-License-Identifier: MIT
--------------------------- MODULE MergeBoundTrace ---------------------------
(***************************************************************************)
(* Trace validation for the bound on unverified merges (mergebound.tla):   *)
(* is a recorded run of tools/agents/merge_lane.py a behavior of the       *)
(* model? One event, one model action, no hidden steps between events      *)
(* (the method of GateTrace.tla and ForemanTrace.tla).                     *)
(*                                                                         *)
(* merge_lane writes one JSON line per event to the file named by          *)
(* $DCFS_MERGEBOUND_TRACE, at the point the event takes effect; //formal's *)
(* merge_lane_trace genrule turns the lines into the TLA+ sequence Events. *)
(* Every event has "ev" and "n" (the code's bound, MAX_UNVERIFIED):        *)
(*   merge_code, merge_doc  a merge landed; "unverified" is the count      *)
(*                          merge_lane computed before it                  *)
(*   refuse                 a code merge was refused; "unverified" is the  *)
(*                          count it saw                                   *)
(*   pass                   the record shows a large-tier pass covering    *)
(*                          the first "at" merges (it is written on every  *)
(*                          run that sees one: a pass already known is no  *)
(*                          model action, and is a repeat here)            *)
(* The bound the model has is the trace's.                                 *)
(***************************************************************************)
EXTENDS mergebound
CONSTANT Events
VARIABLE l
traceVars == <<vars, l>>

Count(ev) == Cardinality({i \in 1..Len(Events) : Events[i].ev = ev})
TraceN == IF Len(Events) = 0 THEN 0 ELSE Events[1].n
\* A refused merge is a code merge a lane still wants.
TraceCode == Count("merge_code") + Count("refuse")
TraceDoc == Count("merge_doc")

TraceInit == Init /\ l = 1
E == Events[l]
Next1 == l' = l + 1

T_MergeCode ==
    /\ E.ev = "merge_code" /\ E.n = N /\ E.unverified = Unverified
    /\ MergeCode /\ Next1
T_MergeDoc ==
    /\ E.ev = "merge_doc" /\ E.n = N /\ E.unverified = Unverified
    /\ MergeDoc /\ Next1
T_Refuse ==
    /\ E.ev = "refuse" /\ E.n = N /\ E.unverified = Unverified
    /\ Refuse /\ Next1
T_Pass ==
    /\ E.ev = "pass" /\ E.n = N
    /\ (Pass(E.at) \/ (E.at <= ver /\ UNCHANGED vars))
    /\ Next1

TraceNext ==
    /\ l <= Len(Events)
    /\ (T_MergeCode \/ T_MergeDoc \/ T_Refuse \/ T_Pass)
TraceEnd == l = Len(Events) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ TraceEnd]_traceVars

\* A trace with no event is a program that wrote none.
NonEmptyTrace == Len(Events) > 0
=============================================================================
