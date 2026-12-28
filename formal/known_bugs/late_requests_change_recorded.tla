\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
------------------- MODULE late_requests_change_recorded --------------------
(***************************************************************************)
(* What this run's own change of a noted object did is recorded.           *)
(*                                                                         *)
(* Expected: RowsTrue is violated: the late request comes after that       *)
(* change.                                                                 *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
