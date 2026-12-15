\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE ident_requests_in_private_ns ---------------------
(***************************************************************************)
(* dcfs's requests made from the private mount namespace its start made    *)
(* the clone in. __is_local_mountpoint looks in the caller's namespace     *)
(* (fs/namespace.c, Linux v6.18), which holds a copy of the host's mounts  *)
(* of the start and none the host made since, so an RMDIR or UNLINK of a   *)
(* name the host mounted on after the start is not refused with EBUSY:     *)
(* it removes the name and detach_mounts detaches the host's mount         *)
(* (kernel_facts_clone_test's                                              *)
(* FromAPrivateNamespaceRmdirDetachesALaterHostMount); a RENAME moves it.  *)
(* Only the clone may be made in the private namespace; the requests run   *)
(* in the host's.                                                          *)
(*                                                                         *)
(* Put in by "requests_in_private_ns" in SubvolBugs. Expected:             *)
(* HostMountsKept is violated: the host unmounts r1 from a and mounts it   *)
(* on b; unlink b.                                                         *)
(***************************************************************************)
EXTENDS MCident
=============================================================================
