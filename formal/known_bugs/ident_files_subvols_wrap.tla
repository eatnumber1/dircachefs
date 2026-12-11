\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE ident_files_subvols_wrap ----------------------
(***************************************************************************)
(* Row F1416's control for MC_ident_files_subvols.cfg: the same files and  *)
(* subvolumes with a tree id at or above 2^63 served instead of refused    *)
(* with ENOTSUP, so 2^63 + its tree id wraps to a nodeid below 2^63. Here  *)
(* SubBase is 8 and s5's tree id 9, so s5 gets nodeid 1, a row's.          *)
(*                                                                         *)
(* Put in by "no_tree_limit" in SubvolBugs. Expected: NodeidKindsDisjoint  *)
(* is violated: behind dcfs's back, s1 at b deleted and s5 made there;     *)
(* look b up: the kernel holds nodeid 1 for s5, a subvolume below SubBase. *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
