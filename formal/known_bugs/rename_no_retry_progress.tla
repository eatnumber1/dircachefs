\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE rename_no_retry_progress ---------------------
(***************************************************************************)
(* Not historical (P6 S1, docs/plan/notes/                                 *)
(* p6-rename-tests-design-2026-10-31.md, section 3.3): a rename that waits *)
(* after its phase 1 did not verify resolves again, but keeps the snapshot *)
(* of D's entries it took at its arrival, so phase 1 never verifies again. *)
(* Put in by overriding RetrySnapshot with dcfs.tla's StaleRetrySnapshot   *)
(* from the configuration.                                                 *)
(*                                                                         *)
(* Expected: RenameReplies is violated (temporal): the rename waits and    *)
(* resolves again forever.                                                 *)
(***************************************************************************)
EXTENDS MC
=============================================================================
