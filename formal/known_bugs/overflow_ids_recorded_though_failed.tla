\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------- MODULE overflow_ids_recorded_though_failed -----------------
(***************************************************************************)
(* Known bug: a request finds other ids and cannot forget the owners, and  *)
(* records what it reads as any other does.                                *)
(***************************************************************************)
EXTENDS overflow_ids
=============================================================================
