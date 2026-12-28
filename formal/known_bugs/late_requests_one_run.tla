\* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
----------------------- MODULE late_requests_one_run ------------------------
(***************************************************************************)
(* A note lasts for one run.                                               *)
(*                                                                         *)
(* Expected: RowsTrue is violated: the run after that records what the     *)
(* late request then changes.                                              *)
(***************************************************************************)
EXTENDS late_requests
=============================================================================
