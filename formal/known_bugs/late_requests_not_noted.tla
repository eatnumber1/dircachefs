\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
---------------------- MODULE late_requests_not_noted -----------------------
(***************************************************************************)
(* A start after a kill notes nothing, as before row F3155.                *)
(*                                                                         *)
(* Expected: RowsTrue is violated: the next run records what the late      *)
(* request then changes.                                                   *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
