\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE ident_decode_crosses_subvols ---------------------
(***************************************************************************)
(* The decode's walk up from a subvolume's root (the plan's slice S5b,     *)
(* step 3, as the plan writes it: openat(fd, "..") up to the source        *)
(* root's identity) going on across another st_dev: a subvolume nested in  *)
(* a subvolume below SOURCE reaches the clone's root through the outer     *)
(* one, so dcfs answers its handle, though it shows the outer one as a     *)
(* stub and refuses inside it; the answered root's ".." is inside that     *)
(* stub. The walk must stop with ESTALE at the first step onto another     *)
(* st_dev.                                                                 *)
(*                                                                         *)
(* Put in by "walk_crosses_subvols" in SubvolBugs. Expected:               *)
(* OnlySourceDecoded is violated: the client presents its built handle of  *)
(* s4, nested in s1; LOOKUP(nodeid, ".") answers with s4.                  *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
