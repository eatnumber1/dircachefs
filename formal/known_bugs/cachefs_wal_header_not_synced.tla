\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE cachefs_wal_header_not_synced -------------------
(***************************************************************************)
(* Known bug: a WAL restart whose new header is not fsynced before the     *)
(* frames that overwrite the old WAL (walFrames' syncHeader, SQLite ticket *)
(* ff5be73dee: an overwritten WAL page persisted out of order). Re-        *)
(* introduced by BugHeaderNotSynced, here on btrfs, where no page is ever  *)
(* torn. Expected: CrashSound is violated: two commits, a checkpoint, a    *)
(* restart's commit whose frames reach the disk while the old header       *)
(* stays: recovery replays a prefix of the old WAL over a database that    *)
(* already holds its end.                                                  *)
(***************************************************************************)
EXTENDS cachefs_wal
=============================================================================
