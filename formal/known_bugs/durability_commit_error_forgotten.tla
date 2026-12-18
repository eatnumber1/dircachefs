\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE durability_commit_error_forgotten -----------------
(***************************************************************************)
(* The code before row F1581: a kSync COMMIT (a mutation's phase 1) whose  *)
(* fsync of the WAL failed (walFrames in wal.c, SQLite 3.53.4) was rolled  *)
(* back and its mutation replied EIO, but the connection kept nothing.     *)
(* Linux had reported the writeback error to that fsync, so the next       *)
(* durable point's returned 0 and an FSYNC replied OK with commits a power *)
(* loss can still take.                                                    *)
(*                                                                         *)
(* Re-introduced by BugCommitErrorForgotten. Expected: FsyncedDurable is   *)
(* violated: a fill, a failed phase 1, a request whose FSYNC replies OK    *)
(* with the fill still losable.                                            *)
(***************************************************************************)
EXTENDS durability
=============================================================================
