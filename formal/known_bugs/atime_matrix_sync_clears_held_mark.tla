\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------- MODULE atime_matrix_sync_clears_held_mark -----------------
(***************************************************************************)
(* Not the code (step 25.28g): a sync point that clears a held file's     *)
(* atime mark without a stat (the former code kept it; since unknown on    *)
(* read, 2026-12-19, a held file's attributes are unknown instead).        *)
(*                                                                         *)
(* Put in by SyncKeepsHeldMark <- Off, the kernel's writer with a marked   *)
(* record committed kSync and no source, under strictatime on ext4.        *)
(* Expected: AtimeEventuallyKnown is violated: the kernel stamped the      *)
(* backing while X was held, and once X is released nothing is left to     *)
(* read the stamp back.                                                    *)
(***************************************************************************)
EXTENDS atime_matrix

Off == FALSE
=============================================================================
