\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE sync_clears_file_in_flight ---------------------
(***************************************************************************)
(* Not the code: a sync point clears F's row as soon as every change of F  *)
(* so far is durable, though a mutation of F is in flight (SyncClearsF     *)
(* without F's guard).                                                     *)
(*                                                                         *)
(* Put in by SyncClearsF <- ClearsWhatIsDurable. Expected:                 *)
(* DirtyBeforeChange is violated: a setattr of F has marked the row, a     *)
(* sync point clears it, nothing being unsynced yet, and the setattr's     *)
(* syscall then changes F with no mark. The premise cell checks that       *)
(* ClearOnlyAfterSync refuses the clear itself.                            *)
(***************************************************************************)
EXTENDS MC

ClearsWhatIsDurable(r) == ~UnsyncedPart(CoverPartF)
=============================================================================
