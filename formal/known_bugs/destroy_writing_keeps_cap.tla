\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------ MODULE destroy_writing_keeps_cap ------------------------
(***************************************************************************)
(* The code of F1555's first version: DESTROY with F still open for        *)
(* writing ends its writes but keeps F's security.capability record,      *)
(* which a getxattr during the open filled present. The kernel then writes *)
(* F through the dead mount: its file_remove_privs of the FUSE file gets   *)
(* ENOTCONN, and the backing filesystem removes the capability itself. The *)
(* stop was clean, so the next start recovers nothing and serves the       *)
(* capability as present.                                                  *)
(*                                                                         *)
(* Put in by DestroyCap <- DestroyKeepsCap. Expected: CacheNeverWrong      *)
(* (CapOK) is violated: a writable open of F; a getxattr fills the         *)
(* capability present; the stop; a write through the dead mount; the       *)
(* start.                                                                  *)
(***************************************************************************)
EXTENDS MC

DestroyKeepsCap(c) == c
=============================================================================
