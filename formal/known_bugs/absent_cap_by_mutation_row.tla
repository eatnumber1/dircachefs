\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE absent_cap_by_mutation_row ---------------------
(***************************************************************************)
(* Not the code: a fill records F's security.capability absent while F may *)
(* be mapped if F's row is a mutation's, though F is no longer open for    *)
(* writing.                                                                *)
(*                                                                         *)
(* Put in by AbsentCapFillable <- ByTheMutationsRow. Expected: CrashSafe   *)
(* is violated: F opened for writing and mapped, its last writable release *)
(* (the capability present), a sync point whose syncfs has begun, a        *)
(* MADV_REMOVE through the mapping that removes the capability in memory,  *)
(* a getxattr that records it absent under the row the writer left, and    *)
(* the sync point, whose syncfs did not flush the punch, clears that row.  *)
(* A power loss brings the capability back on the backing.                 *)
(***************************************************************************)
EXTENDS MC

ByTheMutationsRow == ~fm.dheld /\ (fm.writers > 0 \/ dbCur.fDirty = "mut")
=============================================================================
