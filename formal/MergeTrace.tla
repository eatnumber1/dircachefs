\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE MergeTrace -------------------------------
(***************************************************************************)
(* Trace validation for the merge gate model (mergegate.tla): is a        *)
(* recorded run of tools/agents/merge_lane.py a behavior of the model? The *)
(* method is GateTrace.tla's (formal/README.md, "Trace validation of the   *)
(* gate"): one step per event, the model's action the event stands for,    *)
(* constrained by what the event observed; the trace is valid iff some     *)
(* behavior matches every event, and then TLC's search depth is the number *)
(* of events plus one.                                                     *)
(*                                                                         *)
(* A trace is the lines merge_lane wrote to the file named by             *)
(* DCFS_MERGE_TRACE (DCFS_MERGE_TRACE_DIR/ID.jsonl for the tests), in the  *)
(* order of the record's changes and the merges' decisions. Each line has *)
(* a step ("s", the step a branch `step-NAME` is for, or the step a red    *)
(* target names as its fix) and an event ("ev"):                           *)
(*   mark, clear  "t": the target the record gained or lost                *)
(*   land, refuse "affects": the tests the merge's files reach, "global":  *)
(*                a global build input changed, "docs": docs only         *)
(* The model's constants come from the lines: the steps are those that     *)
(* appear, the targets those named or affected, and what a step affects,   *)
(* whether it is global or docs and which targets it fixes (those its     *)
(* marks name) are the first lines'. A later line of the step must say the *)
(* same.                                                                   *)
(***************************************************************************)
EXTENDS mergegate, Json, IOUtils, Naturals, Sequences, TLC

Log == ndJsonDeserialize(IOEnv.DCFS_TRACE)
NumEvents == Len(Log)

SeqSet(q) == {q[k] : k \in 1..Len(q)}
Lines == 1..NumEvents
Decides(i) == Log[i].ev \in {"land", "refuse"}
Marks(i) == Log[i].ev = "mark"

TraceSups == {Log[i].s : i \in Lines}
TraceTargets ==
    {Log[i].t : i \in {j \in Lines : Log[j].ev \in {"mark", "clear"}}}
    \cup UNION {SeqSet(Log[i].affects) : i \in {j \in Lines : Decides(j)}}

\* The first line of s that carries the constant, if it has one.
DecidingLine(s) == CHOOSE i \in Lines : Decides(i) /\ Log[i].s = s
HasDecision(s) == \E i \in Lines : Decides(i) /\ Log[i].s = s

TraceAffects ==
    [s \in TraceSups |->
        IF HasDecision(s) THEN SeqSet(Log[DecidingLine(s)].affects) ELSE {}]
TraceGlobal ==
    [s \in TraceSups |->
        IF HasDecision(s) THEN Log[DecidingLine(s)].global ELSE FALSE]
TraceDocs ==
    [s \in TraceSups |->
        IF HasDecision(s) THEN Log[DecidingLine(s)].docs ELSE FALSE]
TraceFixes ==
    [s \in TraceSups |->
        {Log[i].t : i \in {j \in Lines : Marks(j) /\ Log[j].s = s}}]

VARIABLE l  \* the next event

traceVars == <<vars, l>>

E == Log[l]
Ev(name) == l <= NumEvents /\ E.ev = name
S == E.s
Next1 == l' = l + 1

\* The line says what the model's constants say of its step.
Consistent ==
    /\ SeqSet(E.affects) = Affects[S]
    /\ E.global = Global[S]
    /\ E.docs = Docs[S]

TraceInit == Init /\ l = 1

T_MarkRed ==
    Ev("mark") /\ E.t \in Fixes[S] /\ MarkRed(S) /\ red' = red \cup {E.t}
    /\ Next1
T_ClearRed ==
    Ev("clear") /\ E.t \in Fixes[S] /\ ClearRed(S) /\ red' = red \ {E.t}
    /\ Next1
T_Land == Ev("land") /\ Consistent /\ Land(S) /\ Next1
T_Refuse == Ev("refuse") /\ Consistent /\ Refuse(S) /\ Next1

TraceNext == T_MarkRed \/ T_ClearRed \/ T_Land \/ T_Refuse
=============================================================================
