\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE sync_born_row_on_file_fsync ---------------------
(***************************************************************************)
(* Not the code, and not historical (step 25.28f's second Opus review,     *)
(* B1): a sync point that takes F's born-dirty row (its create's "mut"     *)
(* row) out of the dirty set on an fsync of F alone, while F's name in D   *)
(* may still be lost (FNameDurable <- FNameDurableAlways, the model before *)
(* the fix). Under ext4 an fsync of F persists F's attributes, not D's     *)
(* entry naming it (ForceKinds: D's metadata goes with D's fsync), so F's  *)
(* row is clean and its object may be gone after a power loss.             *)
(*                                                                         *)
(* Expected, sync_born_row_on_file_fsync.cfg: F's create (D dirty, F's     *)
(* row "mut"), a client's FSYNC of F, whose fsync clears F's row; a power  *)
(* loss may keep the database and lose F's name: CrashSafe is violated.    *)
(* (While F is held the row goes to atime-only, and BornDirty and          *)
(* LostRowProbed fail the same way.) The second configuration,            *)
(* sync_born_row_on_file_fsync_dir_failed.cfg, is the periodic point on    *)
(* arm A with WrittenFileSync = "fsync": F's create, then a point that     *)
(* fsyncs D and F where D's fsync fails (SyncCanFail): D's row stays, F's  *)
(* goes, and the same power loss follows. The fixed model holds in these   *)
(* bounds: MC_sync_ext4_a_keep_born and MC_sync_ext4_a_fsync_born have     *)
(* them (and more).                                                        *)
(***************************************************************************)
EXTENDS MC

FNameDurableAlways(r, done) == TRUE
=============================================================================
