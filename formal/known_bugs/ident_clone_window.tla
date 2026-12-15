\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE ident_clone_window --------------------------
(***************************************************************************)
(* The clone made in the host's mount namespace, then made private with    *)
(* mount_setattr: on Linux 6.15 a mount the host makes below SOURCE        *)
(* between the two propagates into the clone (fs/pnode.h:IS_MNT_NEW at     *)
(* v6.15 no longer counts a mount in an anonymous namespace as new, and    *)
(* fs/pnode.c:need_secondary skips one only from v6.16; the plan's C4),    *)
(* and dcfs serves its root. The design makes the clone in a namespace     *)
(* made private first (russ's answer to the plan's Q1, 2026-12-15): no     *)
(* window on any kernel.                                                   *)
(*                                                                         *)
(* Put in by "clone_then_private" in SubvolBugs. Expected: NoMountServed   *)
(* is violated: dcfs stops; the host unmounts r1 from a; a start clones;   *)
(* r1 is mounted on b before the mount_setattr; look b up.                 *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
