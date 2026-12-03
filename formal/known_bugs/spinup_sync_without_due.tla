\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE spinup_sync_without_due ----------------------
(***************************************************************************)
(* Not the code (step 25.28g): a periodic sync point that runs whatever    *)
(* DirCacheFS::SyncDue says (a timer's sync point with nothing dirty).     *)
(*                                                                         *)
(* Put in by SyncRuns <- On, in MC_spinup_meta.cfg's configuration.       *)
(* Expected: NoSpinup is violated: the disk idle, nothing dirty, a sync    *)
(* point arrives and its syncfs flushes the disk.                          *)
(***************************************************************************)
EXTENDS spinup
=============================================================================
