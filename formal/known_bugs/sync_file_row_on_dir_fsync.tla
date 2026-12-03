\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE sync_file_row_on_dir_fsync ---------------------
(***************************************************************************)
(* Not the code, and not historical (step 25.28f): arm A's sync point     *)
(* takes its fsync of D to cover F's row too (CoversF <- CoversFOnDir),    *)
(* under ext4 with WrittenFileSync = "keep". An fsync of a directory       *)
(* persists none of a regular file's row (dcfs_sync.tla's table: on ext4   *)
(* no delayed allocation, on xfs and btrfs D's own log items alone).       *)
(*                                                                         *)
(* Expected: CrashSafe is violated: D's create (D's row dirty), F's        *)
(* setattr (its row "mut", the backing changed), the sync point: its fsync *)
(* of D persists D alone, ClearDirty takes F's row out with F's new        *)
(* attributes; a power loss keeps that database and loses F's change       *)
(* (FileOK). The fixed model holds in these bounds: MC_sync_ext4_a_keep    *)
(* has them (and more).                                                    *)
(***************************************************************************)
EXTENDS MC

CoversFOnDir(r, done) ==
    \/ done \cap {"syncfs", "fsyncF", "fsyncD"} # {}
    \/ "commit" \in done /\ CommitCoversF(r.fwritten)
=============================================================================
