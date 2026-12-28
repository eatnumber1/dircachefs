\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------------- MODULE InterruptReach ---------------------------
(***************************************************************************)
(* Step 22.5: evidence that every interruption point is reached by an      *)
(* interrupted request, so that InterruptBound and InterruptActedOn are    *)
(* not vacuous there. For each pc of InterruptPcs, an invariant that no    *)
(* slot is ever at it with its interrupt arrived;                          *)
(* interrupt_reach_<pc>_test checks it on a configuration whose requests   *)
(* reach that pc and expects its violation.                               *)
(***************************************************************************)
EXTENDS MC

NeverInterruptedAt(pc) == \A p \in Procs : ~(ps[p].intr /\ ps[p].pc = pc /\ AtInterruptionPoint(ps[p]))

NeverInterruptedAt_RN_probe == NeverInterruptedAt("RN_probe")

\* Every pc above is one of InterruptPcs, and the other way round: a new
\* interruption point needs its reachability test too.
ASSUME InterruptPcs = {"RN_probe"}
=============================================================================
