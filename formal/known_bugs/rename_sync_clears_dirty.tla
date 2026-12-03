\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE rename_sync_clears_dirty ---------------------
(***************************************************************************)
(* Model finding sync_during_mutation (fixed in plan step R4) for a rename *)
(* (P6 S1, docs/plan/notes/p6-rename-tests-design-2026-10-31.md, section   *)
(* 3.3): a sync point clears D's dirty mark while a rename of D is in      *)
(* flight, before its renameat2. Re-introduced by BugSyncIgnoresMutations. *)
(*                                                                         *)
(* Expected: RenameCrashAtomic is violated: the rename's syscall then      *)
(* changes the backing under a clean cache, and a power loss leaves a      *)
(* clean cache whose recovery serves the old names.                        *)
(***************************************************************************)
EXTENDS MC
=============================================================================
