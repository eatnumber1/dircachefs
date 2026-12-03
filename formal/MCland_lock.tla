\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------ MODULE MCland_lock ------------------------------
EXTENDS land_lock
(***************************************************************************)
(* Finite scopes, not deployment limits: three lands (two to race and one *)
(* to wait or to die), one move of main outside them and one killed land. *)
(***************************************************************************)
ThreeLands == {"a", "b", "c"}
=============================================================================
