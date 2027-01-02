\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE cachefs_wal_ckpt_after_failure -------------------
(***************************************************************************)
(* Known bug (row F3273): a checkpoint after an fsync of the WAL has       *)
(* failed. Re-introduced by BugCkptAfterFailure. Its own fsync returns 0,  *)
(* as the failed one left the pages clean, though the disk may lack them.  *)
(* Expected: CrashSound is violated.                                       *)
(***************************************************************************)
EXTENDS cachefs_wal
=============================================================================
