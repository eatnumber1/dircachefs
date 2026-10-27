\* SPDX-License-Identifier: MIT
-------------------------- MODULE MCmergeboundTrace --------------------------
EXTENDS MergeBoundTrace
(***************************************************************************)
(* Synthetic traces: one the model explains, and four it must reject (the  *)
(* faults the bound's guards protect against). The trace of merge_lane's   *)
(* own run is the generated module MCmergeboundReal.                       *)
(***************************************************************************)
ev(e, n, u) == [ev |-> e, n |-> n, unverified |-> u]
Valid == <<
    ev("merge_code", 2, 0), ev("merge_code", 2, 1), ev("merge_doc", 2, 2),
    ev("refuse", 2, 2), [ev |-> "pass", n |-> 2, at |-> 1],
    ev("merge_code", 2, 1), [ev |-> "pass", n |-> 2, at |-> 1]
>>
\* A code merge lands with the bound reached.
OverBound == <<
    ev("merge_code", 2, 0), ev("merge_code", 2, 1), ev("merge_code", 2, 2)
>>
\* A merge reports a count other than the one the record gives.
WrongCount == <<ev("merge_code", 2, 0), ev("merge_code", 2, 0)>>
\* A refusal below the bound.
NeedlessRefuse == <<ev("merge_code", 2, 0), ev("refuse", 2, 1)>>
\* A pass past the last merge.
PassAhead == <<ev("merge_code", 2, 0), [ev |-> "pass", n |-> 2, at |-> 2]>>
=============================================================================
