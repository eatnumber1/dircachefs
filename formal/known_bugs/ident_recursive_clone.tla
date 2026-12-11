\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE ident_recursive_clone ------------------------
(***************************************************************************)
(* The clone of SOURCE's mount taken with AT_RECURSIVE                     *)
(* (fs/namespace.c:vfs_open_tree, Linux v6.18): the mounts below SOURCE    *)
(* come with it, and dcfs serves a mount's root in place of the directory  *)
(* it covers.                                                              *)
(*                                                                         *)
(* Put in by "recursive_clone" in SubvolBugs. Expected: NoMountServed is   *)
(* violated: r1 is mounted on a when dcfs starts; look a up.               *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
