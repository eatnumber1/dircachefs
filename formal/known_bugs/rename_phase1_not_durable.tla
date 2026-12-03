\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
-------------------- MODULE rename_phase1_not_durable --------------------
(***************************************************************************)
(* Crash audit F1 (docs/plan/audits/crash.md; crash_f1_phase1_not_durable) *)
(* for a rename (P6 S1, docs/plan/notes/                                   *)
(* p6-rename-tests-design-2026-10-31.md, section 3.3): phase 1 commits at  *)
(* normal durability, so a power loss may keep the renameat2 and lose the  *)
(* marks. Re-introduced by BugPhase1NotDurable.                            *)
(*                                                                         *)
(* Expected: RenameCrashAtomic is violated: after the rename's syscall a   *)
(* power loss may leave the cache as it was before phase 1, clean, and     *)
(* recovery serves the old names over the backing's new ones.              *)
(***************************************************************************)
EXTENDS MC
=============================================================================
