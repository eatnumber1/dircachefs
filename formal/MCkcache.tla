\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------------- MODULE MCkcache -------------------------------
(***************************************************************************)
(* kcache.tla with its names and objects symmetric, for TLC: no property  *)
(* and no step names an element of either (Init starts D empty), so a     *)
(* state and its renamings are one (safety checking only).                *)
(***************************************************************************)
EXTENDS kcache, TLC

Symmetric == Permutations(Names) \cup Permutations(Objs)
=============================================================================
