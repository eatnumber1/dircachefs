\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE cachefs_wal_restart_keeps_salt -------------------
(***************************************************************************)
(* Known bug: a WAL restart that writes from slot 1 again under the same   *)
(* header (walRestartHdr adds one to salt-1, so a restart's frames never   *)
(* chain from the old header). Re-introduced by BugRestartKeepsSalt.       *)
(* Expected: CrashSound is violated: commits to page 1 in the old WAL, a   *)
(* checkpoint, a restart's commit that a crash loses in part; the old      *)
(* frame in slot 1 still chains from the header, and recovery replays it   *)
(* over a database that already holds the later commit.                    *)
(***************************************************************************)
EXTENDS cachefs_wal
=============================================================================
