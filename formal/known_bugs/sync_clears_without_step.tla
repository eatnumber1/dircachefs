\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE sync_clears_without_step -----------------------
(***************************************************************************)
(* Not the code, and not historical (step 25.28f): arm A's sync point      *)
(* clears the rows of the steps it took, whether or not they succeeded     *)
(* (DoneSteps <- AllTaken), under ext4. A failed fsync persists nothing    *)
(* the model relies on (StepsPersist).                                     *)
(*                                                                         *)
(* Expected: CrashSafe is violated: a create of a in D (D's row dirty),    *)
(* the sync point: its fsync of D fails (EIO), ClearDirty takes D out      *)
(* anyway; a power loss keeps that database and loses the create: a would *)
(* be served present. The fixed model holds in these bounds:               *)
(* MC_sync_ext4_a_keep has them (and more).                                *)
(***************************************************************************)
EXTENDS MC

AllTaken(r) == r.steps
=============================================================================
