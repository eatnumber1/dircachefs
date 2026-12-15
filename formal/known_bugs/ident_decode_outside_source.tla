\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE ident_decode_outside_source ---------------------
(***************************************************************************)
(* The decode of a handle without the below-SOURCE check (the plan's slice *)
(* S5b, step 3): open_by_handle_at as root makes no subtree check of its   *)
(* own (fs/fhandle.c:may_decode_fh, Linux v6.18;                           *)
(* kernel_facts_btrfs_subvol_test's B5), so a handle a client builds for a *)
(* subvolume beside SOURCE (its nodeid from the tree id, its generation    *)
(* from the uuid) opens it, and dcfs serves an object outside SOURCE.      *)
(*                                                                         *)
(* Put in by "no_below_check" in SubvolBugs. Expected: OnlySourceDecoded   *)
(* is violated: the client presents its built handle of s2 (outside) or    *)
(* s4 (nested in s1); LOOKUP(nodeid, ".") answers with it.                 *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
