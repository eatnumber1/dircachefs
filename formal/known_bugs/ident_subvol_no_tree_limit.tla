\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE ident_subvol_no_tree_limit ---------------------
(***************************************************************************)
(* A subvolume whose tree id is 2^63 or more served instead of refused     *)
(* with ENOTSUP: 2^63 + its tree id wraps to a nodeid below 2^63, which    *)
(* can be a row's. Here SubBase is 8 and s5's tree id 9, so s5 gets nodeid *)
(* 1, the first row's.                                                     *)
(*                                                                         *)
(* Put in by "no_tree_limit" in SubvolBugs. Expected: NoBadInode is        *)
(* violated: look b up (s5: nodeid 1, generation 7); look a up: o1 gets    *)
(* row 1, with a fresh generation, while the kernel holds the inode s5's   *)
(* reply made.                                                             *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
