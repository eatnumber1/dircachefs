\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE durability_checkpoint_error_ignored ----------------
(***************************************************************************)
(* The code before row F1581: SQLite's autocheckpoint ran under SQLite's   *)
(* own wal hook, sqlite3WalDefaultHook (main.c, SQLite 3.53.4), which      *)
(* returns SQLITE_OK whatever the checkpoint returned. A checkpoint whose  *)
(* fsync of the WAL failed consumed Linux's one report of the writeback    *)
(* error, so the next durable point's fsync returned 0 and an FSYNC        *)
(* replied OK with commits a power loss can still take.                    *)
(*                                                                         *)
(* Re-introduced by BugCheckpointErrorIgnored. Expected: FsyncedDurable is *)
(* violated: a fill, a failed autocheckpoint, a request whose FSYNC        *)
(* replies OK with the fill still losable.                                 *)
(***************************************************************************)
EXTENDS durability
=============================================================================
