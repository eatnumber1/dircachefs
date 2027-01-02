\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE overflow_ids_kept_from_row ---------------------
(***************************************************************************)
(* Known bug: the kernel keeps an owner from the row though every owner was *)
(* forgotten since it was taken from there.                                *)
(***************************************************************************)
EXTENDS overflow_ids
=============================================================================
