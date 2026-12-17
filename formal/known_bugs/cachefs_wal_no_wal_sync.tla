\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE cachefs_wal_no_wal_sync ----------------------
(***************************************************************************)
(* Known bug: a kSync commit (synchronous=FULL) that returns without an    *)
(* fsync of the WAL (walFrames' sqlite3OsSync at WAL_SYNC_FLAGS). Re-      *)
(* introduced by BugNoWalSync. Expected: CrashSound is violated: a kSync   *)
(* commit, then a crash that keeps none of its frames, while dcfs's axiom  *)
(* has only that commit left.                                              *)
(***************************************************************************)
EXTENDS cachefs_wal
=============================================================================
