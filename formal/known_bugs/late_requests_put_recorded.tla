\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
--------------------- MODULE late_requests_put_recorded ---------------------
(***************************************************************************)
(* What a run itself makes in a noted directory is recorded; what it moves *)
(* there is not.                                                           *)
(*                                                                         *)
(* Expected: RowsTrue is violated: a create was killed; the next run makes *)
(* a file of its own with that name, which the old request then changes.   *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
