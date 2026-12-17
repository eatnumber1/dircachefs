\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE adopted_cap_recorded --------------------------
(***************************************************************************)
(* Not the code: a getxattr of F's security.capability records it while a  *)
(* writable open the start adopted from a dead mount is still open. A      *)
(* write through that open removes it on the backing filesystem alone (the *)
(* kernel's file_remove_privs of the FUSE file gets ENOTCONN), so the      *)
(* record goes stale; a live open's write removes it through the mount.    *)
(*                                                                         *)
(* Put in by CapFillable <- CapFillableAlways. Expected: CacheNeverWrong   *)
(* (CapOK) is violated: a writable open of F; the stop; the start adopts   *)
(* it; a getxattr records the capability; a write through the dead mount.  *)
(***************************************************************************)
EXTENDS MC

CapFillableAlways == TRUE
=============================================================================
