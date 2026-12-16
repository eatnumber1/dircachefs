\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE ident_placeholder_fixed_generation -----------------
(***************************************************************************)
(* The control for MC_ident_placeholders.cfg: every snapshot placeholder   *)
(* gets generation 1, not a random one (S5a's first fix of its review, as  *)
(* 7109adc31 left it). A placeholder's nodeid comes from a counter in the  *)
(* database, which a cache wipe resets and a power loss rolls back, so the *)
(* same (nodeid, generation) is handed out again for another placeholder,  *)
(* and fuse_get_dentry, which compares only the generation, takes an old   *)
(* NFS handle to it (fs/fuse/inode.c, Linux v6.18).                        *)
(*                                                                         *)
(* Put in by "placeholder_fixed_gen" in SubvolBugs. Expected:              *)
(* HandlesResolveToTheirObject is violated: look p1 up (nodeid 12,         *)
(* generation 1); the client takes its handle; stop, wipe, start; look p2 *)
(* up (nodeid 12 again, generation 1): the handle of p1 is accepted and    *)
(* resolves to p2.                                                         *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
