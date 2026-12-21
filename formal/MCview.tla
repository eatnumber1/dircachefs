\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------------------- MODULE MCview --------------------------------
(***************************************************************************)
(* Step 23.8b: MC.tla's View checked by TLC's worker count (a VIEW that    *)
(* merges only equivalent states gives the same distinct-state count       *)
(* whatever the number of workers), and its ground truth with no VIEW.     *)
(* The configurations are view_bisect/*.cfg; the targets atime_view_*_test *)
(* in BUILD.bazel. The bisection's other views are gone (README.md).       *)
(***************************************************************************)
EXTENDS MC

\* FSnapView's premise: no slot's snapshot of F's guard is ahead of it (so
\* only whether it is current matters, and the clock can be zeroed).
FSnapNotAhead == \A p \in Procs : ps[p].fsnap <= fm.seq
=============================================================================
