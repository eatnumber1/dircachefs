\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE late_requests_marks_dropped --------------------
(***************************************************************************)
(* A start that makes an empty cache in the place of another does not note *)
(* what the killed run was changing.                                       *)
(*                                                                         *)
(* Expected: RowsTrue is violated: the start records what the server then  *)
(* changes.                                                                *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
