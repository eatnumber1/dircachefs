\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE ident_shared_propagation ----------------------
(***************************************************************************)
(* The clone left a peer of SOURCE's mount (fs/namespace.c:clone_mnt,      *)
(* Linux v6.18, copies its peer group) instead of made private with        *)
(* mount_setattr: a mount on the source after dcfs starts propagates into  *)
(* the clone, and dcfs serves its root.                                    *)
(*                                                                         *)
(* Put in by "shared_propagation" in SubvolBugs. Expected: NoMountServed   *)
(* is violated: dcfs starts; r1 is mounted on a behind its back; look a    *)
(* up.                                                                     *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
