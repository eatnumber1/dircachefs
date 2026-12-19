\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------------- MODULE stopped_sync_clears -------------------------
(***************************************************************************)
(* F1442: a sync point that "succeeds" over a stopped backing filesystem,  *)
(* as one did over Linux 6.12's ext4 before step 24.4 (its syncfs answers  *)
(* 0 once stopped, writing nothing; dcfs/backing.cc:SyncfsMadeDurable     *)
(* fsyncs the source's root after it since, which fails). The code's sync *)
(* points fail over a stopped filesystem (StopFailsSync); this puts back   *)
(* one whose steps count as done.                                          *)
(*                                                                         *)
(* Put in by StoppedSyncFails <- StopIgnored. Expected: StopSafe is        *)
(* violated: a create of a (phase 1, syscall, phase 3: D dirty), a stop    *)
(* with nologflush that leaves a crash state without a, a sync point whose *)
(* syncfs "succeeds" and whose ClearDirty takes D out of the dirty set: the *)
(* remount brings back the state without a while the cache, no longer     *)
(* dirty, says a is present.                                               *)
(***************************************************************************)
EXTENDS MC
=============================================================================
