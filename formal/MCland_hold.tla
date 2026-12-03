\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE MCland_hold ------------------------------
EXTENDS land_hold
(***************************************************************************)
(* Finite scopes, not deployment limits: three branches that cover the     *)
(* cases of the policy (a clean carried rebase, one whose records do not   *)
(* carry, one that conflicts) and two moves of main besides their merges,  *)
(* enough to move main again after the one pass.                           *)
(***************************************************************************)
ThreeLands == {"carried", "uncarried", "conflict"}
CleanOf == [l \in ThreeLands |-> l # "conflict"]
CarriesOf == [l \in ThreeLands |-> l = "carried"]
=============================================================================
