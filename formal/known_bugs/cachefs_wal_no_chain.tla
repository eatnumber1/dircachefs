\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------ MODULE cachefs_wal_no_chain ------------------------
(***************************************************************************)
(* Known bug: a recovery that checks each frame's salt and own checksum    *)
(* but not the chain (walDecodeFrame's checksum runs over the header and   *)
(* every frame before it). Re-introduced by BugNoChain. Expected:          *)
(* CrashSound is violated: a commit, a two-frame commit, a crash that      *)
(* keeps the first commit and the second frame of the second; recovery     *)
(* keeps the first; a one-frame commit over the lost frame, and a second   *)
(* crash: the stale frame after it, of the same salt and valid by itself,  *)
(* is read as if committed.                                                *)
(***************************************************************************)
EXTENDS cachefs_wal
=============================================================================
