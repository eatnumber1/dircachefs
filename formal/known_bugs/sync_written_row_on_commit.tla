\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE sync_written_row_on_commit ---------------------
(***************************************************************************)
(* Not the code, and not historical (step 25.28f): arm C's sync point      *)
(* takes the btrfs commit to cover F's row whatever it stands for          *)
(* (CoversF <- CoversFOnAnyCommit), ignoring the row's written bit, with   *)
(* every fset a write (FSetWrites <- WriteOnly) and no flushoncommit.      *)
(* Without FLUSHONCOMMIT the commit runs no delalloc flush                 *)
(* (fs/btrfs/transaction.c:2114 (Linux v6.18,                              *)
(* `btrfs_start_delalloc_flush`)), so F's new size and data are not in it. *)
(*                                                                         *)
(* Expected: CrashSafe is violated: F's write (its row "mut", written),    *)
(* the sync point: the commit persists D's metadata but no part of F,      *)
(* ClearDirty takes F's row out with F's new attributes; a power loss      *)
(* keeps that database and loses F's write (FileOK). The fixed model      *)
(* holds in these bounds: MC_sync_btrfs_c_keep has them (and more).        *)
(***************************************************************************)
EXTENDS MC

CoversFOnAnyCommit(r, done) ==
    done \cap {"syncfs", "fsyncF", "commit"} # {}
=============================================================================
