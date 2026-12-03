\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE sync_clears_before_return ----------------------
(***************************************************************************)
(* Not the code, and not historical (step 25.28f): arm A's sync point      *)
(* commits ClearDirty before its backing steps return, under ext4. The     *)
(* steps have persisted nothing yet when the clear commits                 *)
(* (StepsPersist <- NotYetReturned); what they persist once they return    *)
(* comes after the state that breaks the property, so the model leaves it  *)
(* out.                                                                    *)
(*                                                                         *)
(* Expected: ClearedMeansSynced is violated: a create of a in D (D's row   *)
(* dirty), the sync point: its fsync of D has not returned and ClearDirty  *)
(* commits D's row clean while D's entry naming a is unsynced. The fixed   *)
(* model holds in these bounds: MC_sync_ext4_a_keep has them (and more).   *)
(***************************************************************************)
EXTENDS MC

NotYetReturned(r, ok) == bSeq
=============================================================================
