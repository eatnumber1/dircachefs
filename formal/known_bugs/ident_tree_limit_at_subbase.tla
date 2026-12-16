\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE ident_tree_limit_at_subbase ---------------------
(***************************************************************************)
(* The control for MC_ident_placeholder_subvol.cfg: tree ids refused only  *)
(* from SubBase (2^63), as before the placeholders, not from PlaceBase -   *)
(* SubBase (2^62): a subvolume on a tree id in between gets a nodeid among *)
(* the placeholders'.                                                      *)
(*                                                                         *)
(* Put in by "tree_limit_at_subbase" in SubvolBugs. Expected:              *)
(* NodeidKindsDisjoint is violated: look b up: s1, tree id 5, gets nodeid  *)
(* 13, PlaceBase + 1, which the kernel then holds for a subvolume.         *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
